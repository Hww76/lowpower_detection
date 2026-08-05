/**
 * @file inference_engine.h
 * @brief 推理引擎 — 编排检测、跟踪、分析
 *
 * 多 NPU 核心并行推理:
 *   - 创建 N 个 RknnDetector 实例，分别绑定 NPU Core 0/1/2
 *   - 通过 ThreadPool 并行提交推理任务到不同 NPU 核心
 *   - 4 路 framebuffer → 3 个 NPU 核心轮询分配，互斥锁保护
 *
 * 对每路独立运行: 检测 → 跟踪 → 靠近判断 → 行为分析
 * 通过回调通知 Pipeline 状态变化。
 *
 * 参考: mulcamera_capture (rknn_lite 多实例 + ThreadPool 并行调度)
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
#include <future>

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

    /// 初始化（3 个 NPU 核心各创建一个检测器实例）
    bool initialize(const AppConfig& config);

    /// 启动推理线程
    void start(CaptureManager* capture);

    /// 停止推理线程
    void stop();

    /// 设置回调
    void setAlertCallback(AlertCallback cb) { alert_cb_ = std::move(cb); }
    void setRecordFrameCallback(RecordFrameCallback cb) { record_cb_ = std::move(cb); }
    void setResultCallback(ResultCallback cb) { result_cb_ = std::move(cb); }

    /// 通知推理引擎当前是否为 ALERT 模式 (影响跳帧策略)
    /// - WATCH: 每帧从 buffer 取出，仅 1/watch_frame_skip 帧做 NPU 推理+回调，其余丢弃
    /// - ALERT: 每帧从 buffer 取出，仅 1/alert_frame_skip 帧做 NPU 推理，但每帧都回调 (复用检测框)
    void setAlertMode(bool alert);

    bool isRunning() const { return running_.load(); }

private:
    /// 主推理循环：Phase 1 并行 NPU 检测 → Phase 2 串行后处理
    void inferLoop();

    /// 单帧后处理: 跟踪 → 靠近 → 行为 → 画框 (检测结果由外部传入)
    InferResult processResult(const ChannelFrame& cframe, const DetectResult& det);

    /// 仅画框 (不更新 tracker/proximity/behavior)，ALERT 跳帧时复用
    cv::Mat drawBoxesOnly(const cv::Mat& frame, const DetectResult& det);

    /// 转换检测框为 Track 格式
    std::vector<Track> convertDetections(const DetectResult& det);

    AppConfig config_;
    CaptureManager* capture_ = nullptr;  // 不拥有

    // 多 NPU 检测器池（每个 NPU 核心一个实例）
    static constexpr int MAX_NPU_CORES = 3;
    std::unique_ptr<RknnDetector> detectors_[MAX_NPU_CORES];  // 预分配数组
    std::mutex detector_mutexes_[MAX_NPU_CORES];              // std::mutex 不可移动，用数组
    std::atomic<int> rr_counter_{0};                          // 轮询计数器
    int num_detectors_ = 0;                                    // 实际成功初始化的检测器数量

    // 每路独立的跟踪器 + 分析器
    struct ChannelInferContext {
        std::unique_ptr<Tracker> tracker;
        std::unique_ptr<ProximityMonitor> proximity;
        std::unique_ptr<BehaviorAnalyzer> behavior;
        int frame_count = 0;
        DetectResult last_detect_result;  // 缓存最近一次检测结果 (用于跳帧画框)
        InferResult last_full_result;     // 缓存最近一次完整推理结果 (跳帧复用 track/alert 状态)
        bool has_cached_result = false;
    };
    std::vector<ChannelInferContext> channel_ctxs_;

    // 线程池（用于并行提交多 NPU 推理任务）
    std::unique_ptr<dpool::ThreadPool> infer_pool_;

    // 推理线程
    std::thread infer_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::atomic<bool> alert_mode_{false};  // Pipeline 状态: false=WATCH, true=ALERT

    // 回调
    AlertCallback alert_cb_;
    RecordFrameCallback record_cb_;
    ResultCallback result_cb_;
};

} // namespace lpd

#endif // LOW_POWER_INFERENCE_ENGINE_H
