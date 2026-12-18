#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QString>
#include <QThread>
#include <QTimer>

#include <chrono>
#include <cstdio>
#include <thread>

// CPU 占用统计是平台相关的：POSIX 用 getrusage，Windows 用 GetProcessTimes。
// 两者口径一致（都是「进程累计消耗的 CPU 时间」），所以数字可以直接横向对比。
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX          // 不定义 min/max 宏，否则会撞坏 std::min / std::max
#include <windows.h>
#else
#include <sys/resource.h>
#endif

#include "FrameStats.h"
#include "LocalAddresses.h"
#include "TcpVideoSource.h"
#include "VideoWidget.h"

namespace {

// 与 M1a 一致：丢弃前 2 秒样本。窗口创建与首帧上屏的开销不是管线性能。
constexpr int kWarmupSeconds = 2;

using Clock = std::chrono::steady_clock;

// 进程 CPU 占用，单位为「单核的百分之多少」。口径与 M1a 相同，数字可直接对比。
class CpuMeter {
public:
    double samplePercentOfOneCore() {
        const double cpuSec = processCpuSeconds();
        if (cpuSec < 0.0) {
            return -1.0;
        }
        const Clock::time_point now = Clock::now();

        double percent = 0.0;
        if (hasPrevious_) {
            const double wallSec = std::chrono::duration<double>(now - previousWall_).count();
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
    // 进程启动至今累计消耗的 CPU 秒数。取不到时返回负数。
    static double processCpuSeconds() {
#if defined(_WIN32)
        FILETIME creation{}, exitTime{}, kernel{}, user{};
        if (!GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernel, &user)) {
            return -1.0;
        }
        return fileTimeToSeconds(kernel) + fileTimeToSeconds(user);
#else
        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) != 0) {
            return -1.0;
        }
        return toSeconds(usage.ru_utime) + toSeconds(usage.ru_stime);
#endif
    }

#if defined(_WIN32)
    // FILETIME 的单位是 100 纳秒
    static double fileTimeToSeconds(const FILETIME& ft) {
        ULARGE_INTEGER value;
        value.LowPart = ft.dwLowDateTime;
        value.HighPart = ft.dwHighDateTime;
        return static_cast<double>(value.QuadPart) / 1e7;
    }
#else
    static double toSeconds(const timeval& tv) {
        return static_cast<double>(tv.tv_sec) + static_cast<double>(tv.tv_usec) / 1e6;
    }
#endif

    bool hasPrevious_ = false;
    Clock::time_point previousWall_{};
    double previousCpuSec_ = 0.0;
};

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
    // 合计 = 接收端本机管线耗时。端到端延迟还要加上：发送端采集+编码、
    // 网络传输、以及显示链路的固有延迟。这一项是其中可测的那部分。
    line += QStringLiteral(" | 合计 avg=%1 ms").arg(totalAvg, 0, 'f', 2);

    std::fprintf(stderr, "%s\n", qUtf8Printable(line));
}

}  // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("touping-receiver"));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("投屏接收端：TCP 收流 -> FFmpeg 解码 -> 上屏，逐帧计时"));
    parser.addHelpOption();

    QCommandLineOption portOpt({QStringLiteral("p"), QStringLiteral("port")},
                               QStringLiteral("监听端口（默认 52100）"),
                               QStringLiteral("port"), QStringLiteral("52100"));
    parser.addOption(portOpt);

    QCommandLineOption levelOpt(
        {QStringLiteral("l"), QStringLiteral("level")},
        QStringLiteral("解码阶梯：1=软解（默认）2=硬解+CPU回读"),
        QStringLiteral("level"), QStringLiteral("1"));
    parser.addOption(levelOpt);

    QCommandLineOption dumpOpt(QStringLiteral("dump"),
                               QStringLiteral("把收到的裸流落盘（.h264，可用 VLC 直接播）"),
                               QStringLiteral("file"));
    parser.addOption(dumpOpt);
    parser.process(app);

    bool portOk = false;
    const int port = parser.value(portOpt).toInt(&portOk);
    if (!portOk || port <= 0 || port > 65535) {
        std::fprintf(stderr, "端口不合法\n");
        return 2;
    }

    bool levelOk = false;
    const int level = parser.value(levelOpt).toInt(&levelOk);
    if (!levelOk || level < 1 || level > 2) {
        std::fprintf(stderr, "level 必须是 1 或 2\n");
        return 2;
    }

#if !defined(__APPLE__)
    // 别让 --level 2 静默退化成软解：用户以为在做硬解对比，实际测的是软解，
    // 出来的数字是错的还不知道。宁可在这里直接拒绝。
    if (level != 1) {
        std::fprintf(stderr,
                     "当前平台只实现了阶梯 1（软解）。\n"
                     "阶梯 2/3 需要平台自己的硬件后端 —— Windows 上要补一个 D3D11 实现，\n"
                     "见 m1a/src/HwBackend.cpp 的 createBackend()。\n");
        return 2;
    }
#endif

    std::fprintf(stderr, "[recv] CPU 核数=%u（cpu 百分比以单核为 100%% 计）\n",
                 std::thread::hardware_concurrency());

    TcpVideoOptions options;
    options.port = static_cast<quint16>(port);
    options.hwLevel = level;
    options.dumpPath = parser.value(dumpOpt);

    FrameStats stats;
    VideoWidget widget(&stats);
    TcpVideoSource source(options, &stats);
    QThread worker;

    source.moveToThread(&worker);

    // 上屏完成后放行下一帧。必须用回调而不是给 widget 塞一个 TcpVideoSource*：
    // VideoWidget 的 setSource() 收的是 M1a 的 VideoSource*，两个类没有继承关系。
    // 回调在 GUI 线程里被直接调用（见 VideoWidget.h 的说明）。
    widget.setFrameConsumedCallback([&source] { source.frameConsumed(); });

    QObject::connect(&worker, &QThread::started, &source, &TcpVideoSource::run);
    QObject::connect(&source, &TcpVideoSource::frameReady, &widget, &VideoWidget::setFrame);
    QObject::connect(&source, &TcpVideoSource::finished, &worker, &QThread::quit);
    QObject::connect(&source, &TcpVideoSource::failed, &app, [](const QString& message) {
        std::fprintf(stderr, "[recv] 错误: %s\n", qUtf8Printable(message));
    });

    // 把「监听中 / 已连接」反映到窗口标题和画面上，并显示本机 IP + 端口，
    // 让发送端可以直接照着填写。
    const QString baseTitle = QStringLiteral("投屏接收端");
    const quint16 listenPort = static_cast<quint16>(port);
    bool connected = false;

    // 等待连接时的画面引导：显示本机所有可用的 IPv4 地址和端口。
    auto refreshWaitingOverlay = [&widget, &connected, baseTitle, listenPort]() {
        if (connected) {
            return;
        }
        const QList<LocalAddress> addrs = localIpv4Addresses();
        const QString primary = primaryLocalIp(addrs);
        QStringList lines;
        if (primary.isEmpty()) {
            lines << QStringLiteral("未找到可用的局域网 IP");
            lines << QStringLiteral("请检查 Wi-Fi / 网线连接");
        } else {
            lines << QStringLiteral("%1:%2").arg(primary).arg(listenPort);
            for (const LocalAddress& a : addrs) {
                if (a.ip == primary) {
                    continue;
                }
                lines << QStringLiteral("%1:%2  (%3)").arg(a.ip).arg(listenPort).arg(a.interfaceName);
            }
        }
        widget.showOverlay(
            baseTitle,
            QStringLiteral("在发送端填写上面的 IP 和端口，或等待自动发现"),
            lines);
        widget.setWindowTitle(
            primary.isEmpty()
                ? QStringLiteral("%1 — 监听端口 %2，等待连接").arg(baseTitle).arg(listenPort)
                : QStringLiteral("%1 — %2:%3，等待连接").arg(baseTitle, primary).arg(listenPort));
    };

    QObject::connect(&source, &TcpVideoSource::startedListening, &widget,
                     [&widget, refreshWaitingOverlay](quint16 /*p*/) {
                         refreshWaitingOverlay();
                     });
    QObject::connect(&source, &TcpVideoSource::clientConnected, &widget,
                     [&widget, &connected, baseTitle, listenPort](const QString& name, int w, int h, int fps) {
                         connected = true;
                         widget.clearOverlay();
                         // 已连接时也在标题里保留本机地址，方便第二台发送端接入
                         const QString ip = primaryLocalIp(localIpv4Addresses());
                         const QString addr = ip.isEmpty() ? QString()
                                                           : QStringLiteral(" @ %1:%2").arg(ip).arg(listenPort);
                         widget.setWindowTitle(QStringLiteral("%1%2 — %3 (%4x%5 @%6)")
                                                   .arg(baseTitle, addr, name)
                                                   .arg(w)
                                                   .arg(h)
                                                   .arg(fps));
                     });
    QObject::connect(&source, &TcpVideoSource::clientDisconnected, &widget,
                     [&connected, refreshWaitingOverlay]() {
                         connected = false;
                         refreshWaitingOverlay();
                     });

    // 等待连接期间定期刷新，网络变化（切 Wi-Fi、插网线）后地址自动更新。
    QTimer addressTimer;
    QObject::connect(&addressTimer, &QTimer::timeout, &app, [&] {
        if (!connected) {
            refreshWaitingOverlay();
        }
    });
    addressTimer.start(3000);

    CpuMeter cpuMeter;
    int elapsedSeconds = 0;
    QTimer statsTimer;
    QObject::connect(&statsTimer, &QTimer::timeout, &app, [&] {
        ++elapsedSeconds;
        const double cpuPercent = cpuMeter.samplePercentOfOneCore();
        if (elapsedSeconds <= kWarmupSeconds) {
            stats.takeSnapshot();
            std::fprintf(stderr, "[stats] (预热 %d/%d 秒，样本丢弃) cpu=%0.1f%%(单核)\n",
                         elapsedSeconds, kWarmupSeconds, cpuPercent);
            return;
        }
        printSnapshot(stats.takeSnapshot(), cpuPercent);
    });
    statsTimer.start(1000);

    refreshWaitingOverlay();
    widget.show();
    worker.start();

    const int rc = app.exec();

    source.abort();
    worker.quit();
    worker.wait();

    printSnapshot(stats.takeSnapshot(), cpuMeter.samplePercentOfOneCore());
    return rc;
}
