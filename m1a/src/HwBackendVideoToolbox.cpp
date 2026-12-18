#include "HwBackendVideoToolbox.h"

#include <cstdio>

extern "C" {
#include <libavutil/hwcontext.h>
}

VideoToolboxBackend::VideoToolboxBackend(bool zeroCopy) : zeroCopy_(zeroCopy) {}

VideoToolboxBackend::~VideoToolboxBackend() {
    if (deviceCtx_) {
        av_buffer_unref(&deviceCtx_);
    }
}

AVPixelFormat VideoToolboxBackend::pixelFormat() const {
    return AV_PIX_FMT_VIDEOTOOLBOX;
}

bool VideoToolboxBackend::init(AVBufferRef** deviceCtx) {
    const int ret = av_hwdevice_ctx_create(&deviceCtx_, AV_HWDEVICE_TYPE_VIDEOTOOLBOX,
                                           nullptr, nullptr, 0);
    if (ret < 0) {
        std::fprintf(stderr, "[m1a] VideoToolbox 设备创建失败\n");
        return false;
    }
    if (deviceCtx) {
        *deviceCtx = av_buffer_ref(deviceCtx_);
    }
    return true;
}

bool VideoToolboxBackend::supportsZeroCopy() const {
    return zeroCopy_;
}

bool VideoToolboxBackend::presentZeroCopy(AVFrame* frame) {
    // 阶梯 3 的 Metal 上屏尚未实现。
    // 这里明确返回 false，由 VideoSource 回退到 CPU 回读路径 ——
    // 于是此刻 --level 3 的行为等同于 --level 2，而不是静默出错。
    static bool warned = false;
    if (zeroCopy_ && !warned) {
        warned = true;
        std::fprintf(stderr,
                     "[m1a] 警告：零拷贝上屏尚未实现，--level 3 暂时回退到 CPU 回读\n");
    }
    (void)frame;
    return false;
}

const char* VideoToolboxBackend::name() const {
    return zeroCopy_ ? "videotoolbox(zerocopy-待实现)" : "videotoolbox+readback";
}
