#pragma once

#include <QImage>
#include <QObject>
#include <QString>

#include <atomic>

#include "FrameStats.h"
#include "HwBackend.h"

// 解码线程的配置。集中放一处，避免构造函数参数列表继续膨胀。
struct VideoSourceOptions {
    QString path;
    int hwLevel = 1;

    // true  = 按 PTS 对齐到墙钟（模拟真实播放）；
    // false = 尽快解码，用于排查硬件解码器在两次提交之间空转的唤醒开销。
    bool pace = true;

    // 解码线程数。0 = 交给 FFmpeg 自动决定（默认 = 核数）。
    //
    // ★ 这个参数直接决定软解与硬解能不能公平对比：
    //   FFmpeg 默认用「帧级多线程」，会并行解码后续帧，把单帧耗时藏进流水线，
    //   代价是引入 thread_count 帧的额外延迟。
    //   而硬件解码在我们串行的喂包方式下没有可流水的下一个包，只能干等一次异步往返。
    //   所以「帧级线程的软解 vs 串行硬解」是不同口径的对比。
    int decThreads = 0;

    // true = 用「分片线程」替代帧级线程。
    // 分片线程同样并行，但不引入帧级流水延迟 —— 这才是低延迟场景下软解的正确配置，
    // 也是与硬解同口径对比的基准。
    bool sliceThreads = false;
};

// 解码线程：FFmpeg demux + decode -> QImage -> 信号交给 GUI 线程绘制。
//
// 阶梯 1 走软解，解码帧先 sws_scale 转成 BGRA 再上屏。
// 阶梯 2/3 走 HwBackend 的硬件路径。
class VideoSource : public QObject {
    Q_OBJECT

public:
    VideoSource(VideoSourceOptions options, FrameStats* stats,
                QObject* parent = nullptr);
    ~VideoSource() override;

    // 由 GUI 线程在绘制完成后调用，用于背压计数（无锁，跨线程安全）。
    void frameConsumed();

public slots:
    void run();    // 在工作线程里执行解码循环
    void abort();

signals:
    void frameReady(const QImage& image);
    void failed(const QString& message);
    void finished();

private:
    // 在途帧上限：允许 1 帧在绘制 + 1 帧在途。
    // 再多就是在制造延迟，而不是在提高吞吐 —— 实时投屏宁可丢帧也不排队。
    static constexpr int kMaxInFlight = 2;

    VideoSourceOptions options_;
    FrameStats* stats_ = nullptr;
    std::atomic<bool> abort_{false};
    std::atomic<int> inFlight_{0};
};
