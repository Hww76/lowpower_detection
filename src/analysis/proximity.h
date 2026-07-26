/**
 * @file proximity.h
 * @brief 靠近度判断 (基于 bbox 面积占比)
 *
 * 逻辑完全对应 Python modules/proximity.py
 */

#ifndef LOW_POWER_PROXIMITY_H
#define LOW_POWER_PROXIMITY_H

#include "utils/types.h"
#include <vector>
#include <map>
#include <deque>

namespace lpd {

class ProximityMonitor {
public:
    struct Config {
        int history_size = 30;        // 每个 track 的历史长度
        float area_ratio_threshold = 0.12f;  // 面积占比 > 此值 → 靠近
    };

    ProximityMonitor();
    explicit ProximityMonitor(const Config& cfg);

    /// 设置帧尺寸
    void setFrameSize(int w, int h);

    /// 更新所有 track 的状态
    /// @return dict[track_id, ProximityState]
    std::map<int, ProximityState> update(const std::vector<Track>& tracks);

    /// 检查是否有任何人处于 "靠近" 状态
    bool anyClose(const std::map<int, ProximityState>& states) const;

    /// 重置历史
    void reset();

private:
    float calcAreaRatio(const Track& t) const;
    float calcSpeed(int track_id);

    Config config_;
    int frame_w_ = 1;
    int frame_h_ = 1;
    std::map<int, std::deque<float>> history_;  // track_id → 历史面积占比
};

} // namespace lpd

#endif // LOW_POWER_PROXIMITY_H
