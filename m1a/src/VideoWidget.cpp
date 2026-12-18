#include "VideoWidget.h"

#include <QFont>
#include <QPainter>
#include <QPaintEvent>

#include <chrono>

#include "VideoSource.h"

namespace {

qint64 nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

VideoWidget::VideoWidget(FrameStats* stats, QWidget* parent)
    : QWidget(parent), stats_(stats) {
    setWindowTitle(QStringLiteral("m1a · 视频管线验证"));
    setMinimumSize(640, 360);
    // 每帧整屏覆盖，省掉一次背景擦除。
    setAttribute(Qt::WA_OpaquePaintEvent);
}

void VideoWidget::setFrame(const QImage& image) {
    frame_ = image;
    frameArrivedNs_ = nowNs();
    update();  // Qt 会自行合并多次 update，这里不需要限流
}

void VideoWidget::showOverlay(const QString& title, const QString& subtitle,
                              const QStringList& lines) {
    overlayTitle_ = title;
    overlaySubtitle_ = subtitle;
    overlayLines_ = lines;
    overlayVisible_ = true;
    update();
}

void VideoWidget::clearOverlay() {
    if (!overlayVisible_) {
        return;
    }
    overlayVisible_ = false;
    update();
}

void VideoWidget::paintOverlay(QPainter& painter) {
    // 深色底，避免留在最后一帧画面上看不清文字
    painter.fillRect(rect(), QColor(18, 20, 26));

    const int w = width();
    const int h = height();
    int y = h / 2 - 120;

    QFont titleFont = painter.font();
    titleFont.setPixelSize(28);
    titleFont.setBold(true);
    painter.setFont(titleFont);
    painter.setPen(QColor(232, 234, 242));
    painter.drawText(QRect(40, y, w - 80, 44), Qt::AlignHCenter | Qt::AlignVCenter,
                     overlayTitle_);
    y += 56;

    QFont subFont = painter.font();
    subFont.setPixelSize(16);
    subFont.setBold(false);
    painter.setFont(subFont);
    painter.setPen(QColor(150, 160, 185));
    painter.drawText(QRect(40, y, w - 80, 30), Qt::AlignHCenter | Qt::AlignVCenter,
                     overlaySubtitle_);
    y += 56;

    QFont lineFont = painter.font();
    lineFont.setPixelSize(22);
    lineFont.setBold(true);
    painter.setFont(lineFont);
    painter.setPen(QColor(120, 170, 255));
    for (const QString& line : overlayLines_) {
        painter.drawText(QRect(40, y, w - 80, 38), Qt::AlignHCenter | Qt::AlignVCenter, line);
        y += 40;
    }
}

void VideoWidget::paintEvent(QPaintEvent*) {
    const bool hadPendingFrame = (frameArrivedNs_ != 0);

    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);
    if (overlayVisible_ || frame_.isNull()) {
        paintOverlay(painter);
        painter.end();
        // 浮层期间没有真实帧，不记录 Present
        frameArrivedNs_ = 0;
        return;
    }
    if (!frame_.isNull()) {
        // 保持宽高比居中缩放。
        const QSize target = frame_.size().scaled(size(), Qt::KeepAspectRatio);
        const QRect dst(QPoint((width() - target.width()) / 2,
                               (height() - target.height()) / 2),
                        target);
        painter.drawImage(dst, frame_);
        ++paintedCount_;
    }
    painter.end();

    if (hadPendingFrame) {
        // Present = 帧到达窗口 -> 绘制完成，含排队等待。
        // 这个口径在阶梯 3 换掉上屏方式后必须保持一致，否则数字不可比。
        stats_->record(FrameStats::Present, (nowNs() - frameArrivedNs_) / 1e6);
        frameArrivedNs_ = 0;

        // 绘制完成，放行下一帧。
        // 注意：窗口若被遮挡/最小化，paintEvent 不会被调用，
        //       inFlight 会停在 2，解码端持续丢帧 —— 这是符合预期的行为。
        if (onFrameConsumed_) {
            // 接收端走这条：回调里做的是原子减法，GUI 线程直接调用即可
            onFrameConsumed_();
            emit framePainted();
        } else if (source_) {
            source_->frameConsumed();
            emit framePainted();
        }
    }
}
