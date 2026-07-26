/**
 * @file behavior.h
 * @brief 行为分析器 — 基于 bbox 变化率的启发式规则
 *
 * 逻辑完全对应 Python modules/behavior.py
 *
 * 分类标签:
 *   - approaching : 连续多帧靠近
 *   - departing   : 连续多帧远离
 *   - close       : 已处于靠近状态
 *   - stationary  : 面积变化极小
 *   - lingering   : 面积在一定范围内波动 (徘徊)
 *   - detected    : 数据不足，无法判断
 */

#ifndef LOW_POWER_BEHAVIOR_H
#define LOW_POWER_BEHAVIOR_H

#include "utils/types.h"
#include <vector>
#include <map>
#include <deque>
#include <string>

namespace lpd {

class BehaviorAnalyzer {
public:
    struct Config {
        int window_size = 10;                     // 滑动窗口大小
        float approach_speed_threshold = 0.002f;  // 靠近速度阈值
    };

    BehaviorAnalyzer();
    explicit BehaviorAnalyzer(const Config& cfg);

    /// 对所有活跃 track 进行行为分析
    /// @return dict[track_id, BehaviorResult]
    std::map<int, BehaviorResult> analyze(
        const std::vector<Track>& tracks,
        const std::map<int, ProximityState>& proximity_states);

    /// 清空历史状态
    void reset();

private:
    std::string classify(const ProximityState& ps,
                         const std::deque<float>& speed_hist);
    float calcConfidence(const std::deque<float>& speed_hist,
                         const std::string& label);

    Config config_;
    std::map<int, std::deque<float>> speed_history_;  // track_id → 历史速度
};

} // namespace lpd

#endif // LOW_POWER_BEHAVIOR_H
