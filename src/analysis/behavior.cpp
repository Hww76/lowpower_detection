/**
 * @file behavior.cpp
 * @brief 行为分析器 — 基于 bbox 变化率的启发式规则
 *
 * 逻辑对应 Python modules/behavior.py
 *
 * 分类标签:
 *   approaching — 连续多帧面积增长
 *   departing   — 连续多帧面积减小
 *   close       — 已处于靠近状态 + 低速度
 *   stationary  — 面积几乎不变
 *   lingering   — 面积在小范围内波动
 *   detected    — 数据不足
 */

#include "analysis/behavior.h"
#include <algorithm>
#include <cmath>

namespace lpd {

BehaviorAnalyzer::BehaviorAnalyzer() : config_{} {}
BehaviorAnalyzer::BehaviorAnalyzer(const Config& cfg) : config_(cfg) {}

void BehaviorAnalyzer::reset() {
    speed_history_.clear();
}

std::map<int, BehaviorResult> BehaviorAnalyzer::analyze(
    const std::vector<Track>& tracks,
    const std::map<int, ProximityState>& proximity_states) {

    std::map<int, BehaviorResult> results;

    for (const auto& t : tracks) {
        int tid = t.track_id;

        auto pit = proximity_states.find(tid);
        if (pit == proximity_states.end()) continue;

        const auto& ps = pit->second;

        // 维护速度历史
        auto& hist = speed_history_[tid];
        hist.push_back(ps.approach_speed);
        if (static_cast<int>(hist.size()) > config_.window_size)
            hist.pop_front();

        std::string label = classify(ps, hist);
        float conf = calcConfidence(hist, label);

        BehaviorResult br;
        br.track_id  = tid;
        br.label     = label;
        br.confidence = conf;
        results[tid] = br;
    }

    // 清理
    for (auto it = speed_history_.begin(); it != speed_history_.end(); ) {
        bool found = false;
        for (const auto& t : tracks) {
            if (t.track_id == it->first) { found = true; break; }
        }
        if (!found)
            it = speed_history_.erase(it);
        else
            ++it;
    }

    return results;
}

std::string BehaviorAnalyzer::classify(
    const ProximityState& ps,
    const std::deque<float>& speed_hist) {

    if (speed_hist.empty()) return "detected";

    float avg_speed = 0.0f;
    for (float v : speed_hist) avg_speed += v;
    avg_speed /= static_cast<float>(speed_hist.size());

    float thresh = config_.approach_speed_threshold;

    if (ps.is_close && std::abs(avg_speed) < thresh) {
        return "close";
    }

    if (avg_speed > thresh) {
        return "approaching";
    }

    if (avg_speed < -thresh) {
        return "departing";
    }

    // 速度极小 → 检查是否为波动(lingering) 或 静止(stationary)
    if (speed_hist.size() >= 2) {
        float max_v = *std::max_element(speed_hist.begin(), speed_hist.end());
        float min_v = *std::min_element(speed_hist.begin(), speed_hist.end());
        if ((max_v - min_v) > thresh * 0.5f)
            return "lingering";
    }

    if (std::abs(avg_speed) < thresh * 0.5f)
        return "stationary";

    return "detected";
}

float BehaviorAnalyzer::calcConfidence(
    const std::deque<float>& speed_hist,
    const std::string& label) {

    if (speed_hist.size() < 2) return 0.3f;  // 数据不足

    if (label == "detected") return 0.1f;

    // 符号一致性: 同符号的帧占比越高，置信度越高
    int same_sign = 0;
    float ref = speed_hist.back();
    for (float v : speed_hist) {
        if ((ref > 0 && v > 0) || (ref < 0 && v < 0) || (ref == 0 && v == 0))
            same_sign++;
    }

    float consistency = static_cast<float>(same_sign) / speed_hist.size();

    // 样本量大 → 置信度更高
    float size_factor = std::min(1.0f,
        static_cast<float>(speed_hist.size()) / config_.window_size);

    return 0.3f + 0.7f * consistency * size_factor;
}

} // namespace lpd
