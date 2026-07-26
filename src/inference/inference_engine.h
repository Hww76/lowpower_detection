/**
 * @file inference_engine.h
 * @brief 推理引擎 — 编排检测、跟踪、分析
 *
 * 轮询 CaptureManager 的 N 路 FrameBuffer，
 * 对每路独立运行: 检测 → 跟踪 → 靠近判断 → 行为分析
 *
 * 通过回调通知 Pipeline 状态变化。
 */

#ifndef LOW_POWER_INFERENCE_ENGINE_H
#define LOW_POWER_INFERENCE_ENGINE_H

#include "config/app_config.h"
#include "utils/types.h"
#include "utils/thread_pool.hpp"
#include "inference/rknn_detector.h"
#include "inference/tracker.h"
#include "analysis/proximity.h"
#include "analysis/behavior.h"
#include "capture/capture_manager.h"

#include <memory>
#include <thread>
#include <atomic>
#include <functional>
#include <vector>
#include <mutex>

namespace lpd {

class InferenceEngine {
public:
    using AlertCallback = std::function<void(int channel, bool enter_alert)>;
    using RecordFrameCallback = std::function<void(int channel, const cv::Mat& frame)>;
    using ResultCallback = std::function<void(const InferResult& result)>;

    InferenceEngine();
    ~InferenceEngine();

    InferenceEngine(const InferenceEngine&) = delete;
    InferenceEngine& operator=(const InferenceEngine&) = delete;

    /// 初始化
    bool initialize(const AppConfig& config);

    /// 启动推理线程
    void start(CaptureManager* capture);

    /// 停止推理线程
    void stop();

    /// 设置回调
    void setAlertCallback(AlertCallback cb) { alert_cb_ = std::move(cb); }
    void setRecordFrameCallback(RecordFrameCallback cb) { record_cb_ = std::move(cb); }
    void setResultCallback(ResultCallback cb) { result_cb_ = std::move(cb); }

    bool isRunning() const { return running_.load(); }

private:
    void inferLoop();
    InferResult processFrame(const ChannelFrame& cframe);
    std::vector<Track> convertDetections(const DetectResult& det);

    AppConfig config_;
    CaptureManager* capture_ = nullptr;  // 不拥有

    // 检测器 (全局共享一个 RKNN 模型)
    std::unique_ptr<RknnDetector> detector_;

    // 每路独立的跟踪器 + 分析器
    struct ChannelInferContext {
        std::unique_ptr<Tracker> tracker;
        std::unique_ptr<ProximityMonitor> proximity;
        std::unique_ptr<BehaviorAnalyzer> behavior;
        int frame_count = 0;
    };
    std::vector<ChannelInferContext> channel_ctxs_;

    // 线程池
    std::unique_ptr<dpool::ThreadPool> infer_pool_;

    // 推理线程
    std::thread infer_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};

    // 回调
    AlertCallback alert_cb_;
    RecordFrameCallback record_cb_;
    ResultCallback result_cb_;
};

} // namespace lpd

#endif // LOW_POWER_INFERENCE_ENGINE_H
