/**
 * @file pipeline.h
 * @brief 管道调度器 — WATCH/ALERT 状态机
 *
 * 协调 CaptureManager、InferenceEngine、Recorder、StreamPusher 四个模块。
 *
 * 状态机 (每路独立):
 *   WATCH ──有人靠近──▶ ALERT ──无人靠近持续N帧──▶ WATCH
 *
 * 逻辑完全对应 Python video_pipeline.py:SmartPipeline
 */

#ifndef LOW_POWER_PIPELINE_H
#define LOW_POWER_PIPELINE_H

#include "config/app_config.h"
#include "utils/types.h"
#include "capture/capture_manager.h"
#include "inference/inference_engine.h"
#include "recording/recorder.h"
#include "streaming/stream_pusher.h"

#include <memory>
#include <thread>
#include <atomic>
#include <vector>
#include <cstdint>

namespace lpd {

enum class PipelineState {
    WATCH,   // 低帧率监控
    ALERT,   // 高帧率报警 + 录像
};

struct ChannelPipelineState {
    PipelineState state = PipelineState::WATCH;
    int alert_exit_counter = 0;
    int64_t last_alert_end_time_ms = 0;
    int alert_count = 0;
    std::vector<Track> last_detections;
};

class Pipeline {
public:
    Pipeline();
    ~Pipeline();

    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    /// 初始化 (创建子模块, 注册回调)
    bool initialize(const AppConfig& config);

    /// 启动管道 (启动所有子线程)
    void start();

    /// 停止管道
    void stop();

    /// 阻塞运行 (直到收到停止信号)
    void run();

    /// 打印统计信息
    void printStats() const;

private:
    void onInferResult(const InferResult& result);
    void handleWatch(int channel, const InferResult& result);
    void handleAlert(int channel, const InferResult& result);
    void enterAlert(int channel, const InferResult& result);
    void exitAlert(int channel, const InferResult& result);
    bool shouldExitAlert(int channel, const InferResult& result);

    AppConfig config_;

    std::unique_ptr<CaptureManager> capture_;
    std::unique_ptr<InferenceEngine> inference_;
    std::unique_ptr<Recorder> recorder_;
    std::unique_ptr<StreamPusher> stream_pusher_;

    ChannelPipelineState channel_states_[4];

    bool running_ = false;
    std::thread pipeline_thread_;
};

} // namespace lpd

#endif // LOW_POWER_PIPELINE_H
