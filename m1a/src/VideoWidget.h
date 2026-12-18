#pragma once

#include <QImage>
#include <QString>
#include <QStringList>
#include <QWidget>

class QPainter;

#include <functional>

#include "FrameStats.h"

class VideoSource;

// 阶梯 1/2 的上屏实现：把 QImage 画到窗口上。
//
// 它同时承担一件事：测量 Present ——
// 从帧到达窗口到绘制完成的时间，含排队等待。
// 阶梯 3 换掉的是「怎么画」，这个口径不变。
class VideoWidget : public QWidget {
    Q_OBJECT

public:
    explicit VideoWidget(FrameStats* stats, QWidget* parent = nullptr);

    // 必须由 GUI 线程调用。
    void setFrame(const QImage& image);

    // 无画面时的引导浮层（接收端用来显示本机 IP / 端口）。
    // 设置后覆盖在两行/多行文字上；收到画面并不自动清除，
    // 由调用方在连接建立时调用 clearOverlay()。
    void showOverlay(const QString& title, const QString& subtitle,
                     const QStringList& lines);
    void clearOverlay();
    bool overlayVisible() const { return overlayVisible_; }

    // 用于在绘制完成后通知解码线程放行下一帧。
    void setSource(VideoSource* source) { source_ = source; }

    // 同上，但不绑定具体类型。
    //
    // 接收端的 TcpVideoSource 和这里的 VideoSource 是互不相关的两个类，
    // 但它们对 widget 的要求是同一条：「我画完了，你可以放行下一帧」。
    // 让 widget 同时认识两个解码源不划算，所以留一个回调入口。
    //
    // ⚠ 回调是**在 GUI 线程里直接调用**的，不会走事件循环 —— 接收端的
    //    解码线程从不运行事件循环（它阻塞在 waitForReadyRead 上），
    //    用 Qt 信号槽的默认连接会排进一个永远不执行的队列。
    //    回调体内只做原子操作，直接调用是安全的。
    void setFrameConsumedCallback(std::function<void()> callback) {
        onFrameConsumed_ = std::move(callback);
    }

signals:
    void framePainted();

protected:
    void paintEvent(QPaintEvent* event) override;
    void paintOverlay(QPainter& painter);

private:
    QImage frame_;
    FrameStats* stats_ = nullptr;
    VideoSource* source_ = nullptr;
    std::function<void()> onFrameConsumed_;

    // 引导浮层
    bool overlayVisible_ = false;
    QString overlayTitle_;
    QString overlaySubtitle_;
    QStringList overlayLines_;

    // 帧到达窗口的墙钟时刻，用于算 Present。steady_clock 纳秒。
    qint64 frameArrivedNs_ = 0;

    // 画过的帧数，用于确认渲染循环真的在跑（避免"解码在跑但窗口没更新"的假成功）。
    quint64 paintedCount_ = 0;
};
