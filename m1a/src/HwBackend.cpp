#include "HwBackend.h"

#include <cstdio>

#if defined(__APPLE__)
#include "HwBackendVideoToolbox.h"
#endif

namespace {

// 阶梯 1：不做任何硬件加速，解码器直接输出 yuv420p。
// 之所以先做这一级，是为了拿到一组可信的基线数字 ——
// 没有基线，"CPU < 5%" 只是一句空话。
class SoftwareBackend : public HwBackend {
public:
    AVPixelFormat pixelFormat() const override { return AV_PIX_FMT_NONE; }

    bool init(AVBufferRef** deviceCtx) override {
        if (deviceCtx) {
            *deviceCtx = nullptr;
        }
        return true;
    }

    bool supportsZeroCopy() const override { return false; }

    bool presentZeroCopy(AVFrame*) override { return false; }

    const char* name() const override { return "software"; }
};

}  // namespace

std::unique_ptr<HwBackend> createBackend(int level) {
    switch (level) {
    case 1:
        return std::make_unique<SoftwareBackend>();

    case 2:
    case 3:
#if defined(__APPLE__)
        return std::make_unique<VideoToolboxBackend>(/*zeroCopy=*/level == 3);
#else
        // M1b（Windows）在这里接入 HwBackendD3D11，其余代码一行都不用改 ——
        // 这正是 HwBackend 抽象存在的全部意义。
        std::fprintf(stderr,
                     "[m1a] 当前平台尚未实现硬件后端（M1b 待做，见 PLAN.md）\n");
        return nullptr;
#endif

    default:
        std::fprintf(stderr, "[m1a] 未知阶梯: %d（可选 1/2/3）\n", level);
        return nullptr;
    }
}
