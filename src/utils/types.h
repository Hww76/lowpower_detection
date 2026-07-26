/**
 * @file types.h
 * @brief 公共数据结构定义 — 所有模块共享
 *
 * 定义 Track、ProximityState、BehaviorResult 等核心数据结构，
 * 以及模块间通信用的 ChannelFrame、InferResult、StreamTask。
 */

#ifndef LOW_POWER_TYPES_H
#define LOW_POWER_TYPES_H

#include <opencv2/opencv.hpp>
#include <string>
#include <vector>
#include <map>
#include <cstdint>

namespace lpd {

// ================================================================
// 检测与跟踪
// ================================================================

/// 单条跟踪结果 (对应 Python Track)
struct Track {
    int track_id = 0;
    float x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f;
    float confidence = 0.0f;

    float width()  const { return x2 - x1; }
    float height() const { return y2 - y1; }
    float area()   const { return width() * height(); }
    float cx()     const { return (x1 + x2) * 0.5f; }
    float cy()     const { return (y1 + y2) * 0.5f; }
};

// ================================================================
// 靠近判断
// ================================================================

/// 单个人物的靠近状态 (对应 Python ProximityState)
struct ProximityState {
    int track_id = 0;
    float area_ratio = 0.0f;       // bbox 面积 / 帧面积 (0.0 ~ 1.0)
    bool is_close = false;          // area_ratio >= 阈值
    float approach_speed = 0.0f;    // 面积变化率 (正=靠近, 负=远离)
};

// ================================================================
// 行为分析
// ================================================================

/// 单个 track 的行为分析结果 (对应 Python BehaviorResult)
struct BehaviorResult {
    int track_id = 0;
    std::string label;              // "approaching"|"departing"|"close"|"stationary"|"lingering"|"detected"
    float confidence = 0.0f;
};

// ================================================================
// 模块间通信
// ================================================================

/// 采集解码模块 → 推理模块 的数据包
struct ChannelFrame {
    int channel_id = 0;
    cv::Mat frame;                  // BGR 图像 (cv::Mat 引用计数, 轻量拷贝)
    int64_t timestamp_ms = 0;       // 采集时间戳 (epoch ms)
    int64_t frame_index = 0;        // 帧序号 (单调递增)
};

/// 推理模块输出 (供 Pipeline 使用)
struct InferResult {
    int channel_id = 0;
    cv::Mat frame;                               // 标记后的原始帧
    std::vector<Track> tracks;                   // 检测+跟踪结果
    std::map<int, ProximityState> proximity_states;  // key=track_id
    std::map<int, BehaviorResult> behaviors;    // key=track_id
    bool alert_triggered = false;                // 是否触发了 ALERT
    int64_t timestamp_ms = 0;
};

/// 推流任务 (Pipeline → 推流线程)
struct StreamTask {
    int channel_id = 0;
    std::string file_path;          // MP4 文件路径
    int64_t timestamp_ms = 0;
};

} // namespace lpd

#endif // LOW_POWER_TYPES_H
