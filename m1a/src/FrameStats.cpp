#include "FrameStats.h"

#include <algorithm>

const char* FrameStats::stageName(int stage) {
    switch (stage) {
    case Decode:   return "decode";
    case Readback: return "readback";
    case Convert:  return "convert";
    case Present:  return "present";
    default:       return "?";
    }
}

void FrameStats::record(int stage, double ms) {
    if (stage < 0 || stage >= StageCount) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    samples_[stage].push_back(ms);
}

void FrameStats::countFrame() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++frames_;
}

void FrameStats::countDropped() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++dropped_;
}

FrameStats::Snapshot FrameStats::takeSnapshot() {
    std::lock_guard<std::mutex> lock(mutex_);

    Snapshot snap;
    snap.frames = frames_;
    snap.dropped = dropped_;
    snap.empty = (frames_ == 0);

    for (int i = 0; i < StageCount; ++i) {
        std::vector<double>& v = samples_[i];
        if (v.empty()) {
            continue;
        }
        std::sort(v.begin(), v.end());
        double sum = 0.0;
        for (double x : v) {
            sum += x;
        }
        snap.avgMs[i] = sum / static_cast<double>(v.size());
        snap.p95Ms[i] = v[static_cast<size_t>(v.size() * 95 / 100)];
        snap.maxMs[i] = v.back();
        v.clear();
    }

    frames_ = 0;
    dropped_ = 0;
    return snap;
}
