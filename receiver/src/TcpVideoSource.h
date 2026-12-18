#pragma once

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QString>

#include <atomic>

#include "FrameStats.h"
#include "HwBackend.h"

// 接收端的配置。
struct TcpVideoOptions {
    quint16 port = 52100;
    int hwLevel = 1;          // 1=软解 2=硬解+回读（与 M1a 的阶梯一致）
    QString dumpPath;         // 非空则把收到的裸流落盘，便于用 VLC 验证
};

// TCP 收流 -> FFmpeg 解码 -> QImage -> 信号交给 GUI 线程。
//
// 与 M1a 的 VideoSource 区别：输入不是文件，而是网络流。
// 解码、计时、背压三部分的逻辑完全沿用 M1a —— 那部分当时已经验证过。
class TcpVideoSource : public QObject {
    Q_OBJECT

public:
    TcpVideoSource(TcpVideoOptions options, FrameStats* stats, QObject* parent = nullptr);
    ~TcpVideoSource() override;
    // 由 GUI 线程在绘制完成后调用（无锁）。
    void frameConsumed();

    // 在途帧上限，与 M1a 一致：1 帧在绘制 + 1 帧在途。
    // 实时投屏宁可丢帧也不排队 —— 排队是在制造延迟。
    //
    // 公开而非私有：TcpVideoSource.cpp 里负责收流解码的自由函数也要用它，
    // 放在 private 段里那边读不到（编译期就会报访问权限错误）。
    static constexpr int kMaxInFlight = 2;

public slots:
    void run();
    void abort();

signals:
    void frameReady(const QImage& image);
    void failed(const QString& message);
    void finished();
    void startedListening(quint16 port);
    void clientConnected(const QString& name, int width, int height, int fps);
    void clientDisconnected();

private:
    // 接受连接的循环，从 run() 里抽出来：Bonjour 广播需要把注册对象
    // 的生命周期包在循环外面，抽成独立函数两边（macOS / 其他平台）共用。
    void runAcceptLoop(class QTcpServer& server);

    TcpVideoOptions options_;
    FrameStats* stats_ = nullptr;
    std::atomic<bool> abort_{false};
    std::atomic<int> inFlight_{0};
};
