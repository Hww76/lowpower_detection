/**
 * @file tracker.h
 * @brief 简易多目标跟踪器
 *
 * 基于 IoU 匹配的轻量跟踪器，不依赖外部库。
 * 每个 track 维护一个 age 计数器:
 *   - 连续匹配 → age 递增
 *   - 丢失匹配 → age 递减，归零后删除
 *   - 新检测 → 分配新 ID
 *
 * 可替换为 ByteTrack C++ 实现 (后续优化)。
 */

#ifndef LOW_POWER_TRACKER_H
#define LOW_POWER_TRACKER_H

#include "utils/types.h"
#include <vector>
#include <map>
#include <memory>

namespace lpd {

class Tracker {
public:
    /// 配置
    struct Config {
        int max_age = 30;              // 最大丢失帧数 (超时删除)
        int min_hits = 3;              // 最小连续命中数 (确认 track)
        float iou_threshold = 0.3f;    // IoU 匹配阈值
    };

    Tracker();
    explicit Tracker(const Config& cfg);
    ~Tracker() = default;

    /// 更新: 输入检测框列表，返回带 track_id 的结果
    /// @param detections 当前帧检测结果 (x1,y1,x2,y2,conf)
    /// @return 跟踪结果 (track_id 已分配)
    std::vector<Track> update(const std::vector<Track>& detections);

    /// 重置所有 track (切换视频源时调用)
    void reset();

    /// 获取当前活跃 track 数量
    int activeCount() const;

private:
    struct TrackInternal {
        int id;
        int age;
        int hits;
        float x1, y1, x2, y2;
        float confidence;
    };

    float calcIoU(const TrackInternal& a, const TrackInternal& b);
    int next_id_ = 1;

    Config config_;
    std::vector<TrackInternal> tracked_;
};

} // namespace lpd

#endif // LOW_POWER_TRACKER_H
