#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QString>
#include <QThread>
#include <QTimer>

#include <chrono>
#include <cstdio>
#include <thread>

#include <sys/resource.h>

#include "FrameStats.h"
#include "VideoSource.h"
#include "VideoWidget.h"

namespace {

// 预热期样本直接丢弃。
// 首个数据点显示 present avg=115ms / max=332ms —— 那是窗口创建与首帧
// 上屏的开销，不是管线性能。混进稳态统计里会把结论带偏。
constexpr int kWarmupSeconds = 2;

using Clock = std::chrono::steady_clock;

// 进程 CPU 占用，单位为「单核的百分之多少」。
//
// 这是验收标准「CPU < 5%」的直接依据 —— 没有它那条标准无法判定。
// 注意口径：30% 单核 在 8 核机器上是 3.75% 总量，两者很容易被混为一谈，
// 所以打印时明确标注「单核」。
class CpuMeter {
public:
    double samplePercentOfOneCore() {
        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) != 0) {
            return -1.0;
        }
        const double cpuSec =
            toSeconds(usage.ru_utime) + toSeconds(usage.ru_stime);
        const Clock::time_point now = Clock::now();

        double percent = 0.0;
        if (hasPrevious_) {
            const double wallSec =
                std::chrono::duration<double>(now - previousWall_).count();
            if (wallSec > 0.0) {
                percent = (cpuSec - previousCpuSec_) / wallSec * 100.0;
            }
        }
        previousWall_ = now;
        previousCpuSec_ = cpuSec;
        hasPrevious_ = true;
        return percent;
    }

private:
    static double toSeconds(const timeval& tv) {
        return static_cast<double>(tv.tv_sec) + static_cast<double>(tv.tv_usec) / 1e6;
    }

    bool hasPrevious_ = false;
    Clock::time_point previousWall_{};
    double previousCpuSec_ = 0.0;
};

// 统计按秒打印，输出到 stderr，不干扰 stdout。
// 阶梯 1/2/3 用同一格式，才能横向对比。
void printSnapshot(const FrameStats::Snapshot& snap, double cpuPercent) {
    if (snap.empty) {
        return;
    }

    QString line = QStringLiteral("[stats] fps≈%1 dropped=%2 cpu=%3")
                       .arg(snap.frames)
                       .arg(snap.dropped)
                       .arg(cpuPercent, 0, 'f', 1);
    line += QStringLiteral("% (单核)");

    double totalAvg = 0.0;
    for (int i = 0; i < FrameStats::StageCount; ++i) {
        line += QStringLiteral(" | %1 avg=%2 p95=%3 max=%4 ms")
                    .arg(QString::fromLatin1(FrameStats::stageName(i)))
                    .arg(snap.avgMs[i], 0, 'f', 2)
                    .arg(snap.p95Ms[i], 0, 'f', 2)
                    .arg(snap.maxMs[i], 0, 'f', 2);
        totalAvg += snap.avgMs[i];
    }
    // 合计 = 本机管线耗时。M2 接入网络后，这一项要加上网络延迟
    // 才是用户感知的端到端延迟，届时它就是延迟预算的基线。
    line += QStringLiteral(" | 合计 avg=%1 ms").arg(totalAvg, 0, 'f', 2);

    std::fprintf(stderr, "%s\n", qUtf8Printable(line));
}

}  // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("m1a"));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("M1a 视频管线验证：FFmpeg 解码 -> 上屏，逐帧计时"));
    parser.addHelpOption();
    QCommandLineOption levelOpt(
        {QStringLiteral("l"), QStringLiteral("level")},
        QStringLiteral("测试阶梯：1=软解基线 2=硬解+CPU回读 3=硬解零拷贝"),
        QStringLiteral("level"), QStringLiteral("1"));
    parser.addOption(levelOpt);
    // 关闭 PTS 对齐。用于排查一个方法学疑点：
    // 按 PTS 睡到下一帧会让硬件解码器在两次提交之间空转，
    // 每帧都要重新唤醒，于是 decode 里混进了「唤醒开销」而非纯解码耗时。
    // 关掉对齐后 decode 若显著下降，说明阶梯 2 的 5.3ms 里有一部分是空转代价。
    QCommandLineOption noPaceOpt(
        QStringLiteral("no-pace"),
        QStringLiteral("关闭 PTS 对齐，尽快解码（用于排查解码器空转开销）"));
    parser.addOption(noPaceOpt);

    // 下面两个选项是为了让软解与硬解能在同一口径下对比 —— 见 VideoSourceOptions 的注释。
    QCommandLineOption decThreadsOpt(
        QStringLiteral("dec-threads"),
        QStringLiteral("解码线程数（0=FFmpeg 自动，默认即核数）。设 1 可去掉帧级流水。"),
        QStringLiteral("n"), QStringLiteral("0"));
    parser.addOption(decThreadsOpt);

    QCommandLineOption sliceOpt(
        QStringLiteral("slice"),
        QStringLiteral("软解改用分片线程：并行但不引入帧级流水延迟，"
                       "是与硬解同口径对比的正确基准。"));
    parser.addOption(sliceOpt);

    parser.addPositionalArgument(QStringLiteral("file"),
                                 QStringLiteral("测试视频文件（1080p60 H.264）"));
    parser.process(app);

    const QStringList files = parser.positionalArguments();
    if (files.isEmpty()) {
        std::fprintf(stderr, "用法: m1a [--level 1|2|3] <视频文件>\n");
        return 2;
    }

    bool levelOk = false;
    const int level = parser.value(levelOpt).toInt(&levelOk);
    if (!levelOk || level < 1 || level > 3) {
        std::fprintf(stderr, "level 必须是 1/2/3\n");
        return 2;
    }

    std::fprintf(stderr, "[m1a] CPU 核数=%u（cpu 百分比以单核为 100%% 计）\n",
                 std::thread::hardware_concurrency());

    VideoSourceOptions options;
    options.path = files.first();
    options.hwLevel = level;
    options.pace = !parser.isSet(noPaceOpt);
    options.decThreads = parser.value(decThreadsOpt).toInt();
    options.sliceThreads = parser.isSet(sliceOpt);

    if (!options.pace) {
        std::fprintf(stderr, "[m1a] PTS 对齐已关闭（--no-pace）：解码器保持热态\n");
    }

    FrameStats stats;

    VideoWidget widget(&stats);
    VideoSource source(options, &stats);
    QThread worker;

    source.moveToThread(&worker);
    widget.setSource(&source);

    QObject::connect(&worker, &QThread::started, &source, &VideoSource::run);
    QObject::connect(&source, &VideoSource::frameReady, &widget, &VideoWidget::setFrame);
    QObject::connect(&source, &VideoSource::finished, &worker, &QThread::quit);
    QObject::connect(&source, &VideoSource::failed, &app, [](const QString& message) {
        std::fprintf(stderr, "[m1a] 错误: %s\n", qUtf8Printable(message));
        QCoreApplication::exit(1);
    });
    QObject::connect(&worker, &QThread::finished, &app, &QCoreApplication::quit);

    CpuMeter cpuMeter;
    int elapsedSeconds = 0;
    QTimer statsTimer;
    QObject::connect(&statsTimer, &QTimer::timeout, &app, [&] {
        ++elapsedSeconds;
        const double cpuPercent = cpuMeter.samplePercentOfOneCore();
        if (elapsedSeconds <= kWarmupSeconds) {
            stats.takeSnapshot();  // 丢弃预热样本
            std::fprintf(stderr, "[stats] (预热 %d/%d 秒，样本丢弃) cpu=%0.1f%%(单核)\n",
                         elapsedSeconds, kWarmupSeconds, cpuPercent);
            return;
        }
        printSnapshot(stats.takeSnapshot(), cpuPercent);
    });
    statsTimer.start(1000);

    widget.show();
    worker.start();

    const int rc = app.exec();

    source.abort();  // 只写一个 atomic，跨线程安全
    worker.quit();
    worker.wait();

    printSnapshot(stats.takeSnapshot(), cpuMeter.samplePercentOfOneCore());
    return rc;
}
