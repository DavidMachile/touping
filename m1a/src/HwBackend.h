#pragma once

#include <memory>

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/pixfmt.h>
}

struct AVFrame;

// 硬件解码后端抽象接口。
//
// ★ 这是 M1a 最重要的产物：M1b（Windows / D3D11VA）只需要再实现一份，
//   VideoSource / FrameStats / VideoWidget 全部原样复用。
//
// 三级阶梯与实现的对应关系：
//   阶梯 1  软解基线         SoftwareBackend          pixelFormat() 返回 NONE
//   阶梯 2  硬解 + CPU 回读   VideoToolboxBackend      支持零拷贝但故意关掉
//   阶梯 3  硬解零拷贝        VideoToolboxBackend      真正零拷贝上屏
//
// 阶梯 2 之所以要故意走一次 CPU 回读，是为了把「解码省下的」和
// 「回读花掉的」分成两笔账 —— 没有这两笔账，阶梯 3 的收益无法量化。
class HwBackend {
public:
    virtual ~HwBackend() = default;

    // 期望的解码输出像素格式。返回 AV_PIX_FMT_NONE 表示走软解。
    virtual AVPixelFormat pixelFormat() const = 0;

    // 初始化硬件设备。成功时通过 deviceCtx 传出，调用方负责 av_buffer_unref。
    virtual bool init(AVBufferRef** deviceCtx) = 0;

    // 本后端是否具备零拷贝上屏能力（阶梯 1/2 返回 false）。
    virtual bool supportsZeroCopy() const = 0;

    // 零拷贝上屏。返回 true 表示帧已被消费，调用方不得再触碰。
    // 返回 false 时由调用方回退到 av_hwframe_transfer_data + sws_scale。
    virtual bool presentZeroCopy(AVFrame* frame) = 0;

    virtual const char* name() const = 0;
};

// 按阶梯构造后端。
//   level 1 -> 软解基线
//   level 2 -> 硬解 + CPU 回读   （阶梯 2，尚未实现）
//   level 3 -> 硬解零拷贝        （阶梯 3，尚未实现）
// 返回 nullptr 表示该阶梯尚未实现。
std::unique_ptr<HwBackend> createBackend(int level);
