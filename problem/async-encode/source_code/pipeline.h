/**
 * @file pipeline.h
 * @brief 管道调度器 — 全局 WATCH/ALERT 状态机 + 2×2 合成
 *
 * 状态机 (全局):
 *   WATCH ──任意通道有人靠近──▶ ALERT (开始 2×2 录制)
 *   ALERT ──全部通道无靠近持续 hold_time──▶ WATCH (停止录制 + 推流)
 *
 * 2×2 合成: 4 路 640×640 带框帧 → RGA imresize 640×540 tile → 拼接 1280×1080
 */

#ifndef LOW_POWER_PIPELINE_H
#define LOW_POWER_PIPELINE_H

#include "config/app_config.h"
#include "utils/types.h"
#include "capture/capture_manager.h"
#include "inference/inference_engine.h"
#include "recording/recorder.h"
#include "streaming/stream_pusher.h"
#include "streaming/file_sender.h"
#include "sensors/gyro_reader.h"

#include <memory>
#include <thread>
#include <atomic>
#include <array>
#include <cstdint>

namespace lpd {

enum class PipelineState {
    WATCH,   // 低帧率监控
    ALERT,   // 高帧率报警 + 2×2 合成录像
};

class Pipeline {
public:
    Pipeline();
    ~Pipeline();

    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    bool initialize(const AppConfig& config);
    void start();
    void stop();
    void run();
    void printStats() const;

    /// 测试接口: 查询 ALERT 触发次数、生成录像和诊断统计
    int getAlertCount() const { return alert_count_; }
    PipelineState getState() const { return state_; }
    const std::vector<std::string>& getAlertFiles() const { return alert_files_; }
    int getInferResultCount() const { return infer_result_count_; }
    int getTrackFrameCount() const { return track_frame_count_; }
    int getCloseFrameCount() const { return close_frame_count_; }
    float getMaxAreaRatio() const { return max_area_ratio_; }

private:
    /// 接收推理结果回调
    void onInferResult(const InferResult& result);

    /// 进入 ALERT
    void enterAlert();

    /// 退出 ALERT
    void exitAlert();

    /// 检查是否应退出 ALERT (所有通道无 close 超过 hold_time)
    bool shouldExitAlert();

    /// 2×2 合成: 4 路 640×640 → RGA 缩放拼接 → 1280×1080
    cv::Mat composeGrid();

    /// 填充缺失通道为黑色 640×640
    static cv::Mat blackTile(int size);

    AppConfig config_;

    std::unique_ptr<CaptureManager> capture_;
    std::unique_ptr<InferenceEngine> inference_;
    std::unique_ptr<GyroReader> gyro_reader_;
    std::unique_ptr<Recorder> recorder_;
    std::unique_ptr<StreamPusher> stream_pusher_;
    std::unique_ptr<FileSender> file_sender_;

    // 全局状态
    PipelineState state_ = PipelineState::WATCH;
    int64_t last_close_time_ms_ = 0;
    int alert_count_ = 0;
    std::vector<std::string> alert_files_;  // 已生成的录像文件列表

    // 每路最新帧 (640×640 带框 BGR)
    std::array<cv::Mat, 4> latest_frames_;
    std::array<bool, 4> frame_ready_ = {false, false, false, false};

    // 跳帧计数器 (WATCH 模式)
    int watch_frame_count_ = 0;

    // 测试诊断统计
    int infer_result_count_ = 0;
    int track_frame_count_ = 0;
    int close_frame_count_ = 0;
    float max_area_ratio_ = 0.0f;

    bool running_ = false;
    int channel_count_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_PIPELINE_H
