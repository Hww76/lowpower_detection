/**
 * @file proximity.cpp
 * @brief 靠近度判断 — 基于 bbox 面积占比 + 线性回归速度
 *
 * 逻辑对应 Python modules/proximity.py
 * area_ratio = bbox_area / (frame_w * frame_h)
 * approach_speed = 面积占比历史的线性回归斜率 (正数=正在靠近)
 */

#include "analysis/proximity.h"
#include <algorithm>
#include <cmath>

namespace lpd {

ProximityMonitor::ProximityMonitor() : config_{} {}
ProximityMonitor::ProximityMonitor(const Config& cfg) : config_(cfg) {}

void ProximityMonitor::setFrameSize(int w, int h) {
    frame_w_ = std::max(w, 1);
    frame_h_ = std::max(h, 1);
}

void ProximityMonitor::reset() {
    history_.clear();
}

std::map<int, ProximityState> ProximityMonitor::update(const std::vector<Track>& tracks) {
    std::map<int, ProximityState> result;

    for (const auto& t : tracks) {
        float ar = calcAreaRatio(t);
        auto& hist = history_[t.track_id];

        // 维护滑动窗口
        hist.push_back(ar);
        if (static_cast<int>(hist.size()) > config_.history_size)
            hist.pop_front();

        ProximityState ps;
        ps.track_id    = t.track_id;
        ps.area_ratio  = ar;
        ps.is_close    = (ar >= config_.area_ratio_threshold);
        ps.approach_speed = calcSpeed(t.track_id);

        result[t.track_id] = ps;
    }

    // 清理已消失的 track
    for (auto it = history_.begin(); it != history_.end(); ) {
        bool found = false;
        for (const auto& t : tracks) {
            if (t.track_id == it->first) { found = true; break; }
        }
        if (!found)
            it = history_.erase(it);
        else
            ++it;
    }

    return result;
}

bool ProximityMonitor::anyClose(const std::map<int, ProximityState>& states) const {
    for (const auto& kv : states) {
        if (kv.second.is_close) return true;
    }
    return false;
}

float ProximityMonitor::calcAreaRatio(const Track& t) const {
    float frame_area = static_cast<float>(frame_w_) * frame_h_;
    if (frame_area <= 0) return 0.0f;
    return t.area() / frame_area;
}

float ProximityMonitor::calcSpeed(int track_id) {
    auto& hist = history_[track_id];
    int n = static_cast<int>(hist.size());
    if (n < 2) return 0.0f;

    // 简单线性回归: y = a*x + b, 求斜率 a
    double sum_x = 0, sum_y = 0, sum_xy = 0, sum_x2 = 0;
    for (int i = 0; i < n; ++i) {
        double x = static_cast<double>(i);
        double y = static_cast<double>(hist[i]);
        sum_x  += x;
        sum_y  += y;
        sum_xy += x * y;
        sum_x2 += x * x;
    }

    double denom = n * sum_x2 - sum_x * sum_x;
    if (std::abs(denom) < 1e-9) return 0.0f;
    return static_cast<float>((n * sum_xy - sum_x * sum_y) / denom);
}

} // namespace lpd
