#include "TcpVideoSource.h"

#include "Protocol.h"

#include <QAbstractSocket>
#include <QFile>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>

#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>

#ifdef __APPLE__
#include <arpa/inet.h>
#include <dns_sd.h>
#include <unistd.h>
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/rational.h>
#include <libswscale/swscale.h>
}

namespace {

using Clock = std::chrono::steady_clock;

double msBetween(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

#ifdef __APPLE__
// Bonjour/mDNS 广播：让 iOS 端自动发现接收端，不用手填 IP。
//
// 为什么用 dns_sd.h 而不是 Qt 的 QZeroConf：QZeroConf 不在 Qt 发行版里，
// 要额外装；dns_sd 是 macOS 自带的，链接 libSystem 就有，零依赖。
// 服务类型 `_touping._tcp`，实例名 `TouPing <主机名>`，TXT 里带 v=1。
//
// 生命周期：注册跟着进程走。SocketRef 必须一直活着 —— 一旦 release 服务就从
// mDNS 上消失了，iOS 端立刻搜不到。所以用一个 RAII 对象在 run() 里持有到结束。
class BonjourRegistration {
public:
    BonjourRegistration() = default;
    ~BonjourRegistration() { stop(); }

    BonjourRegistration(const BonjourRegistration&) = delete;
    BonjourRegistration& operator=(const BonjourRegistration&) = delete;

    bool start(const char* name, uint16_t port) {
        static const char* kType = "_touping._tcp";
        // DNS-SD 的 TXT 记录必须是「长度前缀」格式：[len][bytes]...
        // 直接传 "v=1\0" 会让第一字节 'v'(0x76) 被当成长度 → kDNSServiceErr_BadParam。
        static const unsigned char kTxt[] = {3, 'v', '=', '1'};

        DNSServiceErrorType err = DNSServiceRegister(
            &ref_,
            /*flags*/ 0,
            /*interfaceIndex*/ kDNSServiceInterfaceIndexAny,
            name,
            kType,
            /*domain*/ nullptr,
            /*host*/ nullptr,
            htons(port),
            static_cast<uint16_t>(sizeof(kTxt)),
            reinterpret_cast<const char*>(kTxt),
            /*callback*/ nullptr,
            /*context*/ nullptr);
        if (err != kDNSServiceErr_NoError) {
            ref_ = nullptr;
            return false;
        }
        return true;
    }

    void stop() {
        if (ref_) {
            DNSServiceRefDeallocate(ref_);
            ref_ = nullptr;
        }
    }

private:
    DNSServiceRef ref_ = nullptr;
};
#endif

// 精确读满 n 字节。
//
// 用短超时轮询而不是无限等待：没有事件循环的线程里，长时间阻塞在
// waitForReadyRead(-1) 会让 abort()（关窗口）无法生效。
// 投屏静止时长时间没有数据是正常的，所以超时后继续等，只有「连接断了」才返回 false。
bool readExact(QTcpSocket* sock, char* dst, qint64 n, const std::atomic<bool>& abort) {
    qint64 got = 0;
    while (got < n) {
        if (abort.load()) {
            return false;
        }
        if (sock->bytesAvailable() == 0) {
            sock->waitForReadyRead(200);
            if (sock->state() != QAbstractSocket::ConnectedState) {
                return false;
            }
            continue;
        }
        const qint64 r = sock->read(dst + got, n - got);
        if (r > 0) {
            got += r;
        } else if (sock->state() != QAbstractSocket::ConnectedState) {
            return false;
        }
    }
    return true;
}

// 单个连接的全部工作：握手 -> 收帧 -> 解码 -> 发信号。
// 返回 false 表示连接结束（正常断开或出错），调用方回到监听状态等下一个。
void serveConnection(QTcpSocket* sock, const TcpVideoOptions& options, FrameStats* stats,
                     const std::atomic<bool>& abort, std::atomic<int>& inFlight,
                     const std::function<void(const QImage&)>& emitFrame,
                     const std::function<void(const QString&)>& emitFail,
                     const std::function<void(const QString&, int, int, int)>& emitConnected) {
    char errBuf[AV_ERROR_MAX_STRING_SIZE] = {0};

    // ── 握手 ────────────────────────────────────────────────────────
    uint8_t fixed[Proto::kHandshakeFixed];
    if (!readExact(sock, reinterpret_cast<char*>(fixed), Proto::kHandshakeFixed, abort)) {
        return;
    }
    const uint8_t nameLen = fixed[7];
    QByteArray nameBytes;
    if (nameLen > 0) {
        nameBytes.resize(nameLen);
        if (!readExact(sock, nameBytes.data(), nameLen, abort)) {
            return;
        }
    }

    const Proto::Handshake hs = Proto::parseHandshake(fixed, nameBytes);
    const uint8_t ack = hs.valid ? Proto::kAckAccept : hs.rejectReason;
    sock->write(reinterpret_cast<const char*>(&ack), 1);
    sock->flush();

    if (!hs.valid) {
        std::fprintf(stderr, "[recv] 握手被拒（reason=%u）\n", ack);
        return;
    }

    std::fprintf(stderr, "[recv] 已连接: \"%s\" %ux%u @%u fps\n",
                 qUtf8Printable(hs.name), hs.width, hs.height, hs.fps);
    emitConnected(hs.name, static_cast<int>(hs.width), static_cast<int>(hs.height),
                  static_cast<int>(hs.fps));

    // ── 解码器 ──────────────────────────────────────────────────────
    // 注意：不设 extradata。协议规定 SPS/PPS 随每个 IDR 在带内发送，
    // 所以解码器靠带内参数集自举 —— 这也是接收端能中途接入、丢帧后自愈的原因。
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) {
        emitFail(QStringLiteral("找不到 H.264 解码器"));
        return;
    }

    AVCodecContext* dec = avcodec_alloc_context3(codec);
    if (!dec) {
        emitFail(QStringLiteral("分配解码器上下文失败"));
        return;
    }
    // 低延迟标志：关闭帧重排缓冲。实时投屏要的是「立刻出画」，不是最高压缩效率。
    dec->flags |= AV_CODEC_FLAG_LOW_DELAY;
    dec->pkt_timebase = AVRational{1, 1000000};  // 协议里 PTS 是微秒

    std::unique_ptr<HwBackend> backend = createBackend(options.hwLevel);
    AVBufferRef* deviceCtx = nullptr;
    if (backend && backend->pixelFormat() != AV_PIX_FMT_NONE) {
        if (!backend->init(&deviceCtx)) {
            emitFail(QStringLiteral("硬件设备初始化失败"));
            avcodec_free_context(&dec);
            return;
        }
        dec->hw_device_ctx = av_buffer_ref(deviceCtx);
        dec->opaque = backend.get();
        dec->get_format = [](AVCodecContext* ctx, const enum AVPixelFormat* pixFmts) {
            const auto* b = static_cast<const HwBackend*>(ctx->opaque);
            if (!b) return AV_PIX_FMT_NONE;
            const AVPixelFormat want = b->pixelFormat();
            for (const enum AVPixelFormat* p = pixFmts; *p != AV_PIX_FMT_NONE; ++p) {
                if (*p == want) return *p;
            }
            return AV_PIX_FMT_NONE;
        };
    }

    if (avcodec_open2(dec, codec, nullptr) < 0) {
        emitFail(QStringLiteral("打开解码器失败"));
        if (deviceCtx) av_buffer_unref(&deviceCtx);
        avcodec_free_context(&dec);
        return;
    }

    AVCodecParserContext* parser = av_parser_init(AV_CODEC_ID_H264);
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    AVFrame* swFrame = nullptr;
    SwsContext* sws = nullptr;

    QFile dump;
    if (!options.dumpPath.isEmpty()) {
        dump.setFileName(options.dumpPath);
        if (dump.open(QIODevice::WriteOnly)) {
            std::fprintf(stderr, "[recv] 裸流落盘: %s\n", qUtf8Printable(options.dumpPath));
        }
    }

    std::fprintf(stderr, "[recv] 后端=%s\n", backend ? backend->name() : "software");

    QByteArray payload;
    uint8_t hdr[Proto::kFrameHeader];
    bool firstFrameLogged = false;

    while (!abort.load()) {
        if (!readExact(sock, reinterpret_cast<char*>(hdr), Proto::kFrameHeader, abort)) {
            std::fprintf(stderr, "[recv] 连接结束（读帧头失败）\n");
            break;
        }
        const uint32_t size = Proto::rd32(hdr);
        const uint64_t ptsUs = Proto::rd64(hdr + 4);

        // 上限是防御性的：真实一帧 1080p H.264 远小于此，
        // 出现异常值说明流已经错位，继续读只会越错越远。
        if (size == 0 || size > 32u * 1024u * 1024u) {
            std::fprintf(stderr, "[recv] 帧长度异常: %u 字节，断开\n", size);
            break;
        }

        payload.resize(static_cast<int>(size));
        if (!readExact(sock, payload.data(), size, abort)) {
            std::fprintf(stderr, "[recv] 连接结束（读帧内容失败）\n");
            break;
        }

        if (dump.isOpen()) {
            dump.write(payload);
        }

        const Clock::time_point tSend = Clock::now();

        // Annex-B 裸流交给 parser 切成访问单元，再送解码器。
        const uint8_t* in = reinterpret_cast<const uint8_t*>(payload.constData());
        int remaining = static_cast<int>(size);
        while (remaining > 0 && !abort.load()) {
            uint8_t* outBuf = nullptr;
            int outSize = 0;
            const int used = av_parser_parse2(parser, dec, &outBuf, &outSize, in, remaining,
                                              AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
            if (used < 0) {
                break;
            }
            in += used;
            remaining -= used;
            if (outSize <= 0) {
                continue;
            }

            // parser 拥有 outBuf，这里只是借指针用一次 ——
            // pkt 没有 buf，所以 av_packet_unref 不会去释放它（这是 FFmpeg 官方示例的用法）。
            pkt->data = outBuf;
            pkt->size = outSize;
            pkt->pts = static_cast<int64_t>(ptsUs);
            pkt->dts = AV_NOPTS_VALUE;

            if (avcodec_send_packet(dec, pkt) < 0) {
                continue;
            }
            pkt->data = nullptr;
            pkt->size = 0;

            while (!abort.load()) {
                const int r = avcodec_receive_frame(dec, frame);
                if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
                    break;
                }
                if (r < 0) {
                    av_strerror(r, errBuf, sizeof(errBuf));
                    std::fprintf(stderr, "[recv] 解码失败: %s\n", errBuf);
                    break;
                }

                stats->record(FrameStats::Decode, msBetween(tSend, Clock::now()));

                if (!firstFrameLogged) {
                    std::fprintf(stderr, "[recv] 首帧已解码 %dx%d\n", frame->width, frame->height);
                    firstFrameLogged = true;
                }

                const Clock::time_point tConvertStart = Clock::now();

                const AVFrame* srcFrame = frame;
                if (backend && backend->pixelFormat() != AV_PIX_FMT_NONE &&
                    frame->format == backend->pixelFormat()) {
                    if (!swFrame) {
                        swFrame = av_frame_alloc();
                    }
                    av_frame_unref(swFrame);
                    if (av_hwframe_transfer_data(swFrame, frame, 0) < 0) {
                        av_frame_unref(frame);
                        continue;
                    }
                    srcFrame = swFrame;
                }
                const Clock::time_point tReadbackDone = Clock::now();
                stats->record(FrameStats::Readback, msBetween(tConvertStart, tReadbackDone));

                const int w = srcFrame->width;
                const int h = srcFrame->height;
                QImage image(w, h, QImage::Format_RGB32);  // 小端下内存布局即 BGRA
                sws = sws_getCachedContext(sws, w, h, static_cast<AVPixelFormat>(srcFrame->format),
                                           w, h, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr,
                                           nullptr);
                if (sws) {
                    uint8_t* dstData[4] = {image.bits(), nullptr, nullptr, nullptr};
                    int dstStride[4] = {static_cast<int>(image.bytesPerLine()), 0, 0, 0};
                    sws_scale(sws, srcFrame->data, srcFrame->linesize, 0, h, dstData, dstStride);
                }
                stats->record(FrameStats::Convert, msBetween(tReadbackDone, Clock::now()));

                // 背压：在途帧达上限就丢帧。实时投屏宁可丢帧也不排队。
                if (inFlight.load(std::memory_order_relaxed) >= TcpVideoSource::kMaxInFlight) {
                    stats->countDropped();
                } else {
                    inFlight.fetch_add(1, std::memory_order_relaxed);
                    emitFrame(image);
                }
                stats->countFrame();

                av_frame_unref(frame);
            }
        }
    }

    if (parser) av_parser_close(parser);
    if (swFrame) av_frame_free(&swFrame);
    if (frame) av_frame_free(&frame);
    if (pkt) av_packet_free(&pkt);
    if (sws) sws_freeContext(sws);
    avcodec_free_context(&dec);
    if (deviceCtx) av_buffer_unref(&deviceCtx);
}

}  // namespace

TcpVideoSource::TcpVideoSource(TcpVideoOptions options, FrameStats* stats, QObject* parent)
    : QObject(parent), options_(std::move(options)), stats_(stats) {}

TcpVideoSource::~TcpVideoSource() {
    abort_.store(true);
}

void TcpVideoSource::frameConsumed() {
    inFlight_.fetch_sub(1, std::memory_order_relaxed);
}

void TcpVideoSource::abort() {
    abort_.store(true);
}

void TcpVideoSource::run() {
    QTcpServer server;
    if (!server.listen(QHostAddress::Any, options_.port)) {
        emit failed(QStringLiteral("端口 %1 监听失败: %2")
                        .arg(options_.port)
                        .arg(server.errorString()));
        return;
    }

    std::fprintf(stderr, "[recv] 正在监听 TCP 端口 %u，等待发送端连接...\n", options_.port);
    emit startedListening(options_.port);

#ifdef __APPLE__
    // 广播 Bonjour 服务，让 iOS 端能自动发现。失败不致命 —— 手填地址仍然可用。
    {
        char hostBuf[256] = {0};
        if (gethostname(hostBuf, sizeof(hostBuf) - 1) != 0) {
            std::snprintf(hostBuf, sizeof(hostBuf), "Mac");
        }
        // 实例名带上主机名，多台电脑时 iOS 端能区分
        std::string inst = std::string("TouPing ") + hostBuf;
        BonjourRegistration bonjour;
        if (bonjour.start(inst.c_str(), options_.port)) {
            std::fprintf(stderr, "[recv] Bonjour 广播: %s（_touping._tcp.%u）\n",
                         inst.c_str(), static_cast<unsigned>(options_.port));
        } else {
            std::fprintf(stderr, "[recv] Bonjour 广播失败（不影响手动填地址连接）\n");
        }
        // bonjour 在作用域结束时注销 —— 和监听同生命周期
        runAcceptLoop(server);
        bonjour.stop();
    }
#else
    runAcceptLoop(server);
#endif

    server.close();
    emit finished();
}

void TcpVideoSource::runAcceptLoop(QTcpServer& server) {
    // 外层循环：一个发送端断开后，回到监听状态等下一个。
    // 不做成「接受一次就退出」，是因为手机切后台、锁屏都会断流，重连应该是自动的。
    while (!abort_.load()) {
        QTcpSocket* sock = nullptr;
        while (!abort_.load()) {
            if (server.waitForNewConnection(200)) {
                sock = server.nextPendingConnection();
                break;
            }
        }
        if (!sock) {
            break;
        }

        bool announced = false;
        serveConnection(sock, options_, stats_, abort_, inFlight_,
                        [this](const QImage& img) { emit frameReady(img); },
                        [this](const QString& m) { emit failed(m); },
                        [this, &announced](const QString& n, int w, int h, int f) {
                            announced = true;
                            emit clientConnected(n, w, h, f);
                        });

        sock->disconnectFromHost();
        sock->deleteLater();
        if (announced) {
            emit clientDisconnected();
        }
        std::fprintf(stderr, "[recv] 等待下一个连接...\n");
    }
}
