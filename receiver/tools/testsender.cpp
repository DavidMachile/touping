// 本机测试发送端。
//
// 读一个 mp4，把其中的 H.264 转成 Annex-B，按投屏协议 v1 发给接收端。
// 用途：在不依赖任何手机的情况下，跑通并测量完整的端到端链路。
//
// 用法:
//   testsender <host> <port> <file.mp4> [--no-pace] [--dump out.h264]
//
//   --no-pace   不按 PTS 节流，尽快发（测吞吐上限用）
//   --dump      把发出的裸流另存一份，可以用 VLC 直接播来验证编码没问题
//
// 注意：这是「重放」而不是「重编码」—— 直接复用 mp4 里已有的 H.264 数据，
// 只做容器格式到 Annex-B 的转换（h264_mp4toannexb 会自动在每个 IDR 前插入
// SPS/PPS，正好满足协议 5.2 的要求）。手机端将来是实时重编码，但走的是同一套线上格式。

#include "Protocol.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QTcpSocket>

#include <chrono>
#include <cstdio>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
}

namespace {

using Clock = std::chrono::steady_clock;

void sleepUntil(Clock::time_point deadline) {
    const auto span = std::chrono::duration_cast<Clock::duration>(deadline - Clock::now());
    if (span.count() > 0) {
        std::this_thread::sleep_for(span);
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    const QStringList args = app.arguments();
    if (args.size() < 4) {
        std::fprintf(stderr,
                     "用法: testsender <host> <port> <file.mp4> [--no-pace] [--dump out.h264]\n");
        return 2;
    }

    const QString host = args.at(1);
    bool portOk = false;
    const quint16 port = static_cast<quint16>(args.at(2).toUShort(&portOk));
    const QString path = args.at(3);
    bool pace = true;
    QString dumpPath;
    for (int i = 4; i < args.size(); ++i) {
        if (args.at(i) == "--no-pace") {
            pace = false;
        } else if (args.at(i) == "--dump" && i + 1 < args.size()) {
            dumpPath = args.at(++i);
        }
    }
    if (!portOk) {
        std::fprintf(stderr, "端口不合法\n");
        return 2;
    }

    char errBuf[AV_ERROR_MAX_STRING_SIZE] = {0};

    // ── 打开文件 ────────────────────────────────────────────────────
    AVFormatContext* fmt = nullptr;
    const QByteArray pathUtf8 = path.toUtf8();
    if (avformat_open_input(&fmt, pathUtf8.constData(), nullptr, nullptr) < 0) {
        std::fprintf(stderr, "打开文件失败: %s\n", pathUtf8.constData());
        return 1;
    }
    if (avformat_find_stream_info(fmt, nullptr) < 0) {
        std::fprintf(stderr, "读取流信息失败\n");
        return 1;
    }
    const int vIdx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vIdx < 0) {
        std::fprintf(stderr, "找不到视频流\n");
        return 1;
    }
    const AVStream* st = fmt->streams[vIdx];
    const AVRational tb = st->time_base;
    const double fps = av_q2d(st->avg_frame_rate);

    // ── Annex-B 转换 ────────────────────────────────────────────────
    const AVBitStreamFilter* bsf = av_bsf_get_by_name("h264_mp4toannexb");
    if (!bsf) {
        std::fprintf(stderr, "找不到 h264_mp4toannexb 过滤器\n");
        return 1;
    }
    AVBSFContext* bsfCtx = nullptr;
    if (av_bsf_alloc(bsf, &bsfCtx) < 0) {
        std::fprintf(stderr, "分配 BSF 失败\n");
        return 1;
    }
    avcodec_parameters_copy(bsfCtx->par_in, st->codecpar);
    bsfCtx->time_base_in = tb;
    if (av_bsf_init(bsfCtx) < 0) {
        std::fprintf(stderr, "初始化 BSF 失败\n");
        return 1;
    }

    // ── 连接 ────────────────────────────────────────────────────────
    QTcpSocket sock;
    std::fprintf(stderr, "[sender] 连接 %s:%u ...\n", qUtf8Printable(host), port);
    sock.connectToHost(host, port);
    if (!sock.waitForConnected(5000)) {
        std::fprintf(stderr, "[sender] 连接失败: %s\n", qUtf8Printable(sock.errorString()));
        return 1;
    }

    // ── 握手 ────────────────────────────────────────────────────────
    const QByteArray hs = Proto::buildHandshake(
        QStringLiteral("testsender"), static_cast<uint32_t>(st->codecpar->width),
        static_cast<uint32_t>(st->codecpar->height),
        static_cast<uint32_t>(fps > 0 ? fps : 60));
    sock.write(hs);
    sock.flush();

    if (!sock.waitForReadyRead(5000)) {
        std::fprintf(stderr, "[sender] 等应答超时\n");
        return 1;
    }
    const QByteArray ack = sock.read(1);
    if (ack.isEmpty() || static_cast<uint8_t>(ack.at(0)) != Proto::kAckAccept) {
        std::fprintf(stderr, "[sender] 接收端拒绝（ack=%d）\n",
                     ack.isEmpty() ? -1 : static_cast<int>(ack.at(0)));
        return 1;
    }

    std::fprintf(stderr, "[sender] 已连接，开始发送 %dx%d @%.1f fps%s\n", st->codecpar->width,
                 st->codecpar->height, fps, pace ? "" : "（不节流）");

    QFile dump;
    if (!dumpPath.isEmpty() && dump.open(QFile::WriteOnly)) {
        std::fprintf(stderr, "[sender] 裸流落盘: %s\n", qUtf8Printable(dumpPath));
    }

    // ── 发送循环 ────────────────────────────────────────────────────
    AVPacket* pkt = av_packet_alloc();
    AVPacket* outPkt = av_packet_alloc();
    int64_t firstPts = AV_NOPTS_VALUE;
    const Clock::time_point wallStart = Clock::now();
    uint64_t framesSent = 0;
    uint64_t bytesSent = 0;

    while (av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index != vIdx) {
            av_packet_unref(pkt);
            continue;
        }

        if (av_bsf_send_packet(bsfCtx, pkt) < 0) {
            av_packet_unref(pkt);
            continue;
        }
        av_packet_unref(pkt);

        while (av_bsf_receive_packet(bsfCtx, outPkt) == 0) {
            if (firstPts == AV_NOPTS_VALUE) {
                firstPts = outPkt->pts;
            }
            const double relSec = (outPkt->pts - firstPts) * av_q2d(tb);
            const uint64_t ptsUs = static_cast<uint64_t>(relSec * 1e6);

            if (pace) {
                const auto deadline =
                    wallStart + std::chrono::duration_cast<Clock::duration>(
                                    std::chrono::duration<double>(relSec));
                sleepUntil(deadline);
            }

            uint8_t hdr[Proto::kFrameHeader];
            Proto::buildFrameHeader(hdr, static_cast<uint32_t>(outPkt->size), ptsUs);
            sock.write(reinterpret_cast<const char*>(hdr), Proto::kFrameHeader);
            if (outPkt->size > 0) {
                sock.write(reinterpret_cast<const char*>(outPkt->data), outPkt->size);
                if (dump.isOpen()) {
                    dump.write(reinterpret_cast<const char*>(outPkt->data), outPkt->size);
                }
            }
            sock.flush();

            if (sock.state() != QAbstractSocket::ConnectedState) {
                std::fprintf(stderr, "[sender] 连接已断开，已发 %llu 帧\n",
                             static_cast<unsigned long long>(framesSent));
                return 1;
            }

            ++framesSent;
            bytesSent += static_cast<uint64_t>(outPkt->size);
            if (framesSent % 60 == 0) {
                const double elapsed =
                    std::chrono::duration<double>(Clock::now() - wallStart).count();
                std::fprintf(stderr, "[sender] 已发 %llu 帧  %.1f MB  %.1f fps\n",
                             static_cast<unsigned long long>(framesSent),
                             bytesSent / 1048576.0, framesSent / (elapsed > 0 ? elapsed : 1));
            }

            av_packet_unref(outPkt);
        }
    }

    std::fprintf(stderr, "[sender] 发送完毕，共 %llu 帧 %.1f MB\n",
                 static_cast<unsigned long long>(framesSent), bytesSent / 1048576.0);

    sock.disconnectFromHost();
    sock.waitForDisconnected(2000);

    av_packet_free(&outPkt);
    av_packet_free(&pkt);
    av_bsf_free(&bsfCtx);
    avformat_close_input(&fmt);
    return 0;
}
