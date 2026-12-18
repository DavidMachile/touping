#pragma once

#include "HwBackend.h"

// VideoToolbox 硬件解码后端。
//
// 阶梯 2 与阶梯 3 共用同一套解码器设置，唯一区别在上屏方式：
//   阶梯 2  zeroCopy=false -> presentZeroCopy() 恒返回 false，
//            VideoSource 走 av_hwframe_transfer_data 回读 + sws_scale
//   阶梯 3  zeroCopy=true  -> presentZeroCopy() 真正零拷贝上屏
//
// 之所以让两者共用解码器设置，是为了让「解码省下的」与「回读花掉的」
// 成为同一管线下可对照的两笔账 —— 换了管线再比就没有意义了。
class VideoToolboxBackend : public HwBackend {
public:
    explicit VideoToolboxBackend(bool zeroCopy);
    ~VideoToolboxBackend() override;

    AVPixelFormat pixelFormat() const override;
    bool init(AVBufferRef** deviceCtx) override;
    bool supportsZeroCopy() const override;
    bool presentZeroCopy(AVFrame* frame) override;
    const char* name() const override;

private:
    bool zeroCopy_ = false;
    AVBufferRef* deviceCtx_ = nullptr;
};
