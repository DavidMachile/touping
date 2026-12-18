#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <vector>

// 逐帧耗时统计。
//
// M1a 的三级阶梯与 M1b（Windows / D3D11VA）共用同一套口径 ——
// 口径不一致的话，三组数字之间不可比，整个 M1 就白做了。
class FrameStats {
public:
    enum Stage : int {
        Decode = 0,   // 送包 + 收帧：纯解码耗时
        Readback,     // 硬件帧回读到 CPU（阶梯 1/3 应恒为 0）
        Convert,      // 像素格式转换（sws_scale）
        Present,      // 帧到达窗口 -> 绘制完成：上屏耗时
        StageCount
    };

    static const char* stageName(int stage);

    // 记录某阶段本帧耗时（毫秒）。线程安全。
    void record(int stage, double ms);

    void countFrame();
    void countDropped();

    struct Snapshot {
        uint64_t frames = 0;
        uint64_t dropped = 0;
        bool empty = true;
        std::array<double, StageCount> avgMs{};
        std::array<double, StageCount> p95Ms{};
        std::array<double, StageCount> maxMs{};
    };

    // 取走当前区间的统计并清零，用于按秒打印。
    Snapshot takeSnapshot();

private:
    std::mutex mutex_;
    std::vector<double> samples_[StageCount];
    uint64_t frames_ = 0;
    uint64_t dropped_ = 0;
};
