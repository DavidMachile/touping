#include "VideoSource.h"

#include <QByteArray>
#include <QString>

#include <chrono>
#include <cstdio>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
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

// 可中断休眠：分片睡，保证 abort() 能及时生效，
// 否则关窗时要等一整帧的间隔才退出。
void interruptibleSleep(double ms, const std::atomic<bool>& abort) {
    // 注意：duration<double, milli> 不能直接加到 steady_clock 的 time_point 上
    //（需要 double -> long long 的隐式收窄，duration 禁止这种转换），必须显式 cast。
    const auto span = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double, std::milli>(ms));
    const auto deadline = Clock::now() + span;
    while (!abort.load() && Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

// 把后端期望的像素格式交回给解码器。
// C 回调无法捕获上下文，所以走后端指针经 ctx->opaque 传递。
enum AVPixelFormat getHwFormat(AVCodecContext* ctx, const enum AVPixelFormat* pixFmts) {
    const auto* backend = static_cast<const HwBackend*>(ctx->opaque);
    if (!backend) {
        return AV_PIX_FMT_NONE;
    }
    const AVPixelFormat want = backend->pixelFormat();
    for (const enum AVPixelFormat* p = pixFmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == want) {
            return *p;
        }
    }
    return AV_PIX_FMT_NONE;
}

// FFmpeg 资源集中释放，避免在错误分支里到处写 goto。
struct FfmpegGuard {
    AVFormatContext* fmt = nullptr;
    AVCodecContext* dec = nullptr;
    SwsContext* sws = nullptr;
    AVPacket* pkt = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* swFrame = nullptr;  // 硬件帧回读的目标
    AVBufferRef* deviceCtx = nullptr;

    ~FfmpegGuard() {
        if (swFrame) av_frame_free(&swFrame);
        if (frame) av_frame_free(&frame);
        if (pkt) av_packet_free(&pkt);
        if (sws) sws_freeContext(sws);
        if (dec) avcodec_free_context(&dec);
        if (fmt) avformat_close_input(&fmt);
        if (deviceCtx) av_buffer_unref(&deviceCtx);
    }
};

}  // namespace

VideoSource::VideoSource(VideoSourceOptions options, FrameStats* stats,
                         QObject* parent)
    : QObject(parent), options_(std::move(options)), stats_(stats) {}

VideoSource::~VideoSource() {
    abort_.store(true);
}

void VideoSource::frameConsumed() {
    inFlight_.fetch_sub(1, std::memory_order_relaxed);
}

void VideoSource::abort() {
    abort_.store(true);
}

void VideoSource::run() {
    FfmpegGuard g;
    char errBuf[AV_ERROR_MAX_STRING_SIZE] = {0};

    auto fail = [&](const QString& what, int err) {
        av_strerror(err, errBuf, sizeof(errBuf));
        emit failed(QStringLiteral("%1: %2").arg(what, QString::fromUtf8(errBuf)));
    };

    const QByteArray pathUtf8 = options_.path.toUtf8();
    int ret = avformat_open_input(&g.fmt, pathUtf8.constData(), nullptr, nullptr);
    if (ret < 0) {
        fail(QStringLiteral("打开文件失败"), ret);
        return;
    }

    ret = avformat_find_stream_info(g.fmt, nullptr);
    if (ret < 0) {
        fail(QStringLiteral("读取流信息失败"), ret);
        return;
    }

    const int videoIdx = av_find_best_stream(g.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (videoIdx < 0) {
        emit failed(QStringLiteral("找不到视频流"));
        return;
    }
    const AVStream* stream = g.fmt->streams[videoIdx];

    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        emit failed(QStringLiteral("找不到解码器"));
        return;
    }

    g.dec = avcodec_alloc_context3(codec);
    if (!g.dec) {
        emit failed(QStringLiteral("分配解码器上下文失败"));
        return;
    }
    avcodec_parameters_to_context(g.dec, stream->codecpar);

    // 阶梯 1 -> 软解；阶梯 2/3 -> VideoToolbox（createBackend 会打印原因）
    std::unique_ptr<HwBackend> backend = createBackend(options_.hwLevel);
    if (!backend) {
        return;
    }
    if (backend->pixelFormat() != AV_PIX_FMT_NONE) {
        if (!backend->init(&g.deviceCtx)) {
            emit failed(QStringLiteral("硬件设备初始化失败"));
            return;
        }
        g.dec->hw_device_ctx = av_buffer_ref(g.deviceCtx);
        // 让解码器把硬件帧直接交出来，而不是自动回读成 CPU 帧。
        // 少了这一步，阶梯 2/3 会在无声无息中退化成软解。
        g.dec->opaque = backend.get();
        g.dec->get_format = &getHwFormat;
    }

    // ★ 软解与硬解能否公平对比，取决于这两个设置。
    // 不设 slice 时 FFmpeg 默认走帧级多线程：并行度高，
    // 但会把单帧耗时藏进流水线，同时引入 thread_count 帧的延迟 ——
    // 与「串行喂包、干等一次异步往返」的硬件解码不是同一个口径。
    if (options_.decThreads > 0) {
        g.dec->thread_count = options_.decThreads;
    } else if (options_.sliceThreads) {
        // 分片线程需要 ≥2 个线程才会生效。
        // 实测发现 thread_count 保持 0 时 FFmpeg 未必启用多线程（日志显示 线程=none(1)），
        // 于是 --slice 会变成空操作 —— 这里显式补上线程数。
        const unsigned cores = std::thread::hardware_concurrency();
        g.dec->thread_count = (cores > 1) ? static_cast<int>(cores) : 2;
    }
    if (options_.sliceThreads) {
        g.dec->thread_type = FF_THREAD_SLICE;
    }

    ret = avcodec_open2(g.dec, codec, nullptr);
    if (ret < 0) {
        fail(QStringLiteral("打开解码器失败"), ret);
        return;
    }

    g.pkt = av_packet_alloc();
    g.frame = av_frame_alloc();
    if (!g.pkt || !g.frame) {
        emit failed(QStringLiteral("分配 packet/frame 失败"));
        return;
    }

    // 打印实际生效的线程模式 —— 这是判断软解数字是否与硬解同口径的依据。
    const char* threadKind =
        (g.dec->active_thread_type & FF_THREAD_SLICE)   ? "slice"
        : (g.dec->active_thread_type & FF_THREAD_FRAME) ? "frame"
                                                        : "none";
    std::fprintf(stderr,
                 "[m1a] 后端=%s 解码器=%s 分辨率=%dx%d 阶梯=%d 线程=%s(%d)%s\n",
                 backend->name(), codec->name, g.dec->width, g.dec->height,
                 options_.hwLevel, threadKind, g.dec->thread_count,
                 options_.pace ? "" : " [no-pace]");

    const AVRational timeBase = stream->time_base;
    bool gotFirstFrame = false;
    int64_t firstPts = 0;
    Clock::time_point wallStart;

    while (!abort_.load()) {
        ret = av_read_frame(g.fmt, g.pkt);
        if (ret < 0) {
            break;  // 文件读完（或出错），先简单退出，不循环播放
        }
        if (g.pkt->stream_index != videoIdx) {
            av_packet_unref(g.pkt);
            continue;
        }

        const Clock::time_point tSend = Clock::now();
        ret = avcodec_send_packet(g.dec, g.pkt);
        av_packet_unref(g.pkt);
        if (ret < 0) {
            continue;
        }

        while (!abort_.load()) {
            ret = avcodec_receive_frame(g.dec, g.frame);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                break;
            }
            if (ret < 0) {
                fail(QStringLiteral("解码失败"), ret);
                return;
            }

            const Clock::time_point tDecoded = Clock::now();
            stats_->record(FrameStats::Decode, msBetween(tSend, tDecoded));

            // 按 PTS 对齐到墙钟，否则解码能跑多快就跑多快，
            // 测出来的耗时和真实播放场景不是一回事。
            // 代价：硬件解码器在两次提交之间空转，每帧要重新唤醒 ——
            // 这个开销会混进 decode 计时。用 --no-pace 可以量化它。
            if (options_.pace && g.frame->pts != AV_NOPTS_VALUE) {
                const double ptsSec = g.frame->pts * av_q2d(timeBase);
                if (!gotFirstFrame) {
                    firstPts = g.frame->pts;
                    wallStart = Clock::now();
                    gotFirstFrame = true;
                }
                const double targetSec = ptsSec - (firstPts * av_q2d(timeBase));
                const double elapsedSec =
                    std::chrono::duration<double>(Clock::now() - wallStart).count();
                const double sleepMs = (targetSec - elapsedSec) * 1000.0;
                if (sleepMs > 1.0) {
                    interruptibleSleep(sleepMs, abort_);
                }
            }
            if (abort_.load()) {
                break;
            }

            const Clock::time_point tConvertStart = Clock::now();

            // 阶梯 3：硬件帧直接交给上屏，不经过 CPU。
            // 命中这条分支时 readback 与 convert 都应恒为 0 —— 那两个 0 就是零拷贝的证据。
            if (backend->supportsZeroCopy() && backend->presentZeroCopy(g.frame)) {
                stats_->record(FrameStats::Readback, 0.0);
                stats_->record(FrameStats::Convert, msBetween(tConvertStart, Clock::now()));
                stats_->countFrame();
                av_frame_unref(g.frame);
                continue;
            }

            // 阶梯 1/2：先拿到 CPU 可访问的帧。
            //   阶梯 1  解码帧本就是 yuv420p，直接用
            //   阶梯 2  是硬件格式，必须先回读 ——
            //           这笔开销正是阶梯 3 要消掉的东西，所以单独占一级计时
            const AVFrame* srcFrame = g.frame;
            if (backend->pixelFormat() != AV_PIX_FMT_NONE &&
                g.frame->format == backend->pixelFormat()) {
                if (!g.swFrame) {
                    g.swFrame = av_frame_alloc();
                }
                if (!g.swFrame) {
                    emit failed(QStringLiteral("分配回读帧失败"));
                    return;
                }
                av_frame_unref(g.swFrame);
                const int tr = av_hwframe_transfer_data(g.swFrame, g.frame, 0);
                if (tr < 0) {
                    fail(QStringLiteral("硬件帧回读失败"), tr);
                    return;
                }
                srcFrame = g.swFrame;
            }
            const Clock::time_point tReadbackDone = Clock::now();
            stats_->record(FrameStats::Readback, msBetween(tConvertStart, tReadbackDone));

            const int w = srcFrame->width;
            const int h = srcFrame->height;
            QImage image(w, h, QImage::Format_RGB32);  // 小端下内存布局即 BGRA
            g.sws = sws_getCachedContext(g.sws, w, h,
                                         static_cast<AVPixelFormat>(srcFrame->format),
                                         w, h, AV_PIX_FMT_BGRA,
                                         SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (!g.sws) {
                emit failed(QStringLiteral("创建 sws 上下文失败"));
                return;
            }
            uint8_t* dstData[4] = {image.bits(), nullptr, nullptr, nullptr};
            int dstStride[4] = {static_cast<int>(image.bytesPerLine()), 0, 0, 0};
            sws_scale(g.sws, srcFrame->data, srcFrame->linesize, 0, h, dstData, dstStride);

            stats_->record(FrameStats::Convert, msBetween(tReadbackDone, Clock::now()));

            // 背压：在途帧已达上限就丢帧。
            // 实时投屏宁可丢帧也不排队 —— 排队是在制造延迟，不是在提高吞吐。
            if (inFlight_.load(std::memory_order_relaxed) >= kMaxInFlight) {
                stats_->countDropped();
            } else {
                inFlight_.fetch_add(1, std::memory_order_relaxed);
                emit frameReady(image);
            }
            stats_->countFrame();

            av_frame_unref(g.frame);
        }
    }

    std::fprintf(stderr, "[m1a] 解码结束\n");
    emit finished();
}
