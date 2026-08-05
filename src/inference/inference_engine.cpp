/**
 * @file inference_engine.cpp
 * @brief 推理引擎实现 — 多 NPU 核心并行推理
 *
 * 架构:
 *   - 3 个 RknnDetector 实例，分别绑定 NPU Core 0/1/2
 *   - inferLoop 分两阶段:
 *       Phase 1: 轮询 4 路 FrameBuffer，通过 ThreadPool 并行提交到不同 NPU 核心
 *       Phase 2: 收集检测结果，串行执行跟踪/靠近/行为分析（每路独立上下文）
 *
 * 资源调度: 4 framebuffer → 3 NPU 核心，轮询分配 + 互斥锁保护
 *   负载不均时某路会短暂等待，但 WATCH 模式（跳帧）下几乎无竞争
 *
 * 参考: mulcamera_capture/main.cpp (多 rknn_lite + global_pool 并行调度)
 */

#include "inference/inference_engine.h"
#include "utils/logger.h"
#include "utils/performance.h"
#include <chrono>
#include <thread>

namespace lpd {

InferenceEngine::InferenceEngine() = default;

InferenceEngine::~InferenceEngine() {
    stop();
}

bool InferenceEngine::initialize(const AppConfig& config) {
    config_ = config;

    // 创建 3 个 RKNN 检测器，分别绑定 NPU Core 0/1/2
    // RK3588 三核 NPU，每个核心加载同一模型，独立上下文
    const int npu_cores[MAX_NPU_CORES] = {1, 2, 3};  // 1=Core0, 2=Core1, 3=Core2

    for (int i = 0; i < MAX_NPU_CORES; i++) {
        auto det = std::make_unique<RknnDetector>();
        if (!det->init(config.model_path, npu_cores[i],
                       config.conf_threshold, config.nms_threshold)) {
            LOG_ERROR("[InferenceEngine] NPU Core %d 检测器初始化失败", i);
            // 容错: 部分核心失败仍可继续运行
            continue;
        }
        detectors_[num_detectors_] = std::move(det);
        num_detectors_++;
    }
    if (num_detectors_ == 0) {
        LOG_ERROR("[InferenceEngine] 所有 NPU 核心初始化失败");
        return false;
    }

    // 创建线程池 (检测器数量 + 1 用于缓冲)
    infer_pool_ = std::make_unique<dpool::ThreadPool>(num_detectors_ + 1);

    LOG_INFO("[InferenceEngine] 初始化完成 (model=%s, img_size=%d, npu_cores=%d)",
             config.model_path.c_str(), config.img_size, num_detectors_);
    return true;
}

void InferenceEngine::start(CaptureManager* capture) {
    capture_ = capture;
    if (!capture_) {
        LOG_ERROR("[InferenceEngine] CaptureManager 为空");
        return;
    }

    int n = capture_->getChannelCount();

    // 为每路创建独立的跟踪和分析上下文（frame_size = 640×640）
    channel_ctxs_.resize(n);
    for (int i = 0; i < n; ++i) {
        auto& ctx = channel_ctxs_[i];
        Tracker::Config tracker_cfg;
        tracker_cfg.max_age  = config_.tracker_max_age;
        tracker_cfg.min_hits = config_.tracker_min_hits;
        ctx.tracker = std::make_unique<Tracker>(tracker_cfg);
        ProximityMonitor::Config proximity_cfg;
        proximity_cfg.area_ratio_threshold = config_.proximity_area_ratio;
        ctx.proximity = std::make_unique<ProximityMonitor>(proximity_cfg);
        ctx.proximity->setFrameSize(config_.img_size, config_.img_size);  // 640×640
        ctx.behavior  = std::make_unique<BehaviorAnalyzer>();
    }

    stop_flag_.store(false);
    running_.store(true);
    infer_thread_ = std::thread(&InferenceEngine::inferLoop, this);

    LOG_INFO("[InferenceEngine] 推理线程已启动 (%d channels, %d npu cores)",
             n, num_detectors_);
}

void InferenceEngine::stop() {
    stop_flag_.store(true);
    running_.store(false);
    if (infer_thread_.joinable()) infer_thread_.join();
    LOG_INFO("[InferenceEngine] 已停止");
}

// ================================================================
// 主循环: Phase 1 并行 NPU 检测 → Phase 2 串行后处理
//
// 跳帧策略 (由 alert_mode_ 决定):
//   WATCH: 每帧从 buffer 消费，仅 1/watch_frame_skip 帧做 NPU 推理+回调
//          其余帧直接丢弃 (不推理、不回调)，buffer 不堆积
//   ALERT: 每帧从 buffer 消费，仅 1/alert_frame_skip 帧做 NPU 推理
//          但每帧都回调 Pipeline (复用缓存检测框)，确保 compose+record 不丢帧
// ================================================================

void InferenceEngine::setAlertMode(bool alert) {
    bool was_alert = alert_mode_.exchange(alert);
    if (was_alert != alert) {
        // 模式切换时清除缓存标记，强制下一帧做完整 NPU 推理
        for (auto& ctx : channel_ctxs_) {
            ctx.has_cached_result = false;
            ctx.frame_count = 0;
        }
        LOG_INFO("[InferenceEngine] 模式切换: %s → %s",
                 was_alert ? "ALERT" : "WATCH",
                 alert ? "ALERT" : "WATCH");
    }
}

void InferenceEngine::inferLoop() {
    using namespace std::chrono;
    int n = capture_->getChannelCount();

    while (!stop_flag_.load()) {
        auto iter_start = steady_clock::now();

        // ============================================================
        // Phase 1: 收集所有通道的帧，按模式决定是否跳帧
        // ============================================================
        struct InferTask {
            int channel_id;
            int64_t timestamp_ms;
            int frame_index;
            cv::Mat original_frame;
            std::future<DetectResult> future;
            bool use_cached = false;
            DetectResult cached_result;
        };
        std::vector<InferTask> tasks;

        bool is_alert = alert_mode_.load();
        int skip_interval = is_alert ? config_.alert_frame_skip : config_.watch_frame_skip;
        if (skip_interval < 1) skip_interval = 1;

        for (int ch = 0; ch < n; ++ch) {
            ChannelFrame cframe;
            if (!capture_->tryGetFrame(ch, cframe)) continue;
            if (cframe.frame.empty()) continue;

            auto& ctx = channel_ctxs_[ch];
            ctx.frame_count++;

            // FPS 统计 (每帧都计数，跳帧也算处理)
            if (is_alert) {
                StatsCollector::instance().tickAlertFrame();
            } else {
                StatsCollector::instance().tickWatchFrame();
            }

            // 判断是否跳帧
            bool do_skip = (skip_interval > 1) && ctx.has_cached_result
                           && (ctx.frame_count % skip_interval != 0);

            if (is_alert) {
                // ---- ALERT 模式: 每帧都回调，复用检测框 ----
                if (do_skip) {
                    InferTask task;
                    task.channel_id     = ch;
                    task.timestamp_ms   = cframe.timestamp_ms;
                    task.frame_index    = cframe.frame_index;
                    task.original_frame = cframe.frame;
                    task.use_cached     = true;
                    task.cached_result  = ctx.last_detect_result;
                    tasks.push_back(std::move(task));
                } else {
                    int det_idx = rr_counter_.fetch_add(1, std::memory_order_relaxed) % num_detectors_;
                    auto future = infer_pool_->submit(
                        [this, det_idx, frame = cframe.frame]() -> DetectResult {
                            std::lock_guard<std::mutex> lock(detector_mutexes_[det_idx]);
                            return detectors_[det_idx]->infer(frame);
                        });
                    InferTask task;
                    task.channel_id     = ch;
                    task.timestamp_ms   = cframe.timestamp_ms;
                    task.frame_index    = cframe.frame_index;
                    task.original_frame = cframe.frame;
                    task.use_cached     = false;
                    task.future         = std::move(future);
                    tasks.push_back(std::move(task));
                }
            } else {
                // ---- WATCH 模式: 仅推理帧回调，跳帧直接丢弃 ----
                if (do_skip) {
                    // 帧已从 buffer 消费，不做任何处理 (不推理、不回调)
                    continue;
                }
                int det_idx = rr_counter_.fetch_add(1, std::memory_order_relaxed) % num_detectors_;
                auto future = infer_pool_->submit(
                    [this, det_idx, frame = cframe.frame]() -> DetectResult {
                        std::lock_guard<std::mutex> lock(detector_mutexes_[det_idx]);
                        return detectors_[det_idx]->infer(frame);
                    });
                InferTask task;
                task.channel_id     = ch;
                task.timestamp_ms   = cframe.timestamp_ms;
                task.frame_index    = cframe.frame_index;
                task.original_frame = cframe.frame;
                task.use_cached     = false;
                task.future         = std::move(future);
                tasks.push_back(std::move(task));
            }
        }

        // ============================================================
        // Phase 2: 后处理 + 回调
        // ALERT: 所有帧都走这里 (含跳帧复用的)
        // WATCH: 仅推理帧走这里
        // ============================================================

        for (auto& task : tasks) {
            int ch = task.channel_id;
            if (ch < 0 || ch >= static_cast<int>(channel_ctxs_.size())) continue;
            auto& ctx = channel_ctxs_[ch];

            ChannelFrame cframe;
            cframe.channel_id   = task.channel_id;
            cframe.timestamp_ms = task.timestamp_ms;
            cframe.frame_index  = task.frame_index;
            cframe.frame        = task.original_frame;

            if (task.use_cached) {
                // ---- ALERT 跳帧: 只画框，不更新 tracker/proximity ----
                // 轨迹和靠近状态复用上次完整推理结果，避免缓存检测框
                // 让 tracker 来回 toggle，导致 track 无法清除、hold_time 无法触发
                DetectResult det = task.cached_result;
                InferResult result;
                result.channel_id       = ch;
                result.timestamp_ms     = cframe.timestamp_ms;
                result.frame            = drawBoxesOnly(cframe.frame, det);
                result.tracks           = ctx.last_full_result.tracks;
                result.proximity_states = ctx.last_full_result.proximity_states;
                result.behaviors        = ctx.last_full_result.behaviors;
                result.alert_triggered  = ctx.last_full_result.alert_triggered;

                if (result_cb_) result_cb_(result);
            } else {
                // ---- 完整推理: NPU 检测 → 后处理 ----
                DetectResult det = task.future.get();
                ctx.last_detect_result = det;
                ctx.has_cached_result = true;

                InferResult result = processResult(cframe, det);

                // 缓存完整结果 (供 ALERT 跳帧复用)
                ctx.last_full_result = result;

                if (result_cb_) result_cb_(result);
            }
        }

        // 记录推理延迟 (仅对真正做了后处理的帧)
        if (!tasks.empty()) {
            auto iter_end = steady_clock::now();
            double total_ms = duration<double, std::milli>(iter_end - iter_start).count();
            double per_frame_ms = total_ms / static_cast<double>(tasks.size());
            for (size_t i = 0; i < tasks.size(); ++i) {
                StatsCollector::instance().recordInferenceLatency(per_frame_ms);
            }
        }

        if (tasks.empty()) {
            std::this_thread::sleep_for(milliseconds(5));
        }
    }
}

// ================================================================
// 单帧后处理: 跟踪 → 靠近 → 行为 → 画框
// (检测结果由 Phase 1 传入，此处不执行 NPU 推理)
// ================================================================

InferResult InferenceEngine::processResult(const ChannelFrame& cframe,
                                            const DetectResult& det) {
    InferResult result;
    result.channel_id   = cframe.channel_id;
    result.timestamp_ms = cframe.timestamp_ms;

    int ch = cframe.channel_id;
    if (ch < 0 || ch >= static_cast<int>(channel_ctxs_.size())) return result;

    auto& ctx = channel_ctxs_[ch];

    // Step 1: 转换检测结果为 Track 格式
    std::vector<Track> detections = convertDetections(det);

    // 无人检测: 立即清除所有 track 和靠近状态
    // 避免 zombie track 的旧坐标被 proximity 误判为 "仍靠近"
    if (detections.empty()) {
        ctx.tracker->reset();
        ctx.proximity->reset();
        result.alert_triggered = false;
        // 画空帧(无框)
        cv::Mat annotated(cv::Size(config_.img_size, config_.img_size), CV_8UC3,
                          cv::Scalar(0, 0, 0));
        if (!cframe.frame.empty()) {
            cv::Mat display_frame;
            if (cframe.frame.cols != config_.img_size ||
                cframe.frame.rows != config_.img_size) {
                cv::resize(cframe.frame, display_frame,
                           cv::Size(config_.img_size, config_.img_size));
            } else {
                display_frame = cframe.frame.clone();
            }
            display_frame.copyTo(annotated);
        }
        result.frame = annotated;
        return result;
    }

    // Step 2: 跟踪
    std::vector<Track> tracks = ctx.tracker->update(detections);

    // Step 3: 靠近判断
    auto proximity_states = ctx.proximity->update(tracks);

    // Step 4: 行为分析
    auto behaviors = ctx.behavior->analyze(tracks, proximity_states);

    // Step 5: 在 640×640 图像上画框
    // 将原帧缩放到推理分辨率用于显示
    cv::Mat annotated(cv::Size(config_.img_size, config_.img_size), CV_8UC3,
                      cv::Scalar(0, 0, 0));

    cv::Mat display_frame;
    if (!cframe.frame.empty()) {
        if (cframe.frame.cols != config_.img_size ||
            cframe.frame.rows != config_.img_size) {
            cv::resize(cframe.frame, display_frame,
                       cv::Size(config_.img_size, config_.img_size));
        } else {
            display_frame = cframe.frame.clone();
        }
        display_frame.copyTo(annotated);
    }

    // 画检测框
    for (const auto& t : tracks) {
        cv::Scalar color(0, 255, 0);  // 绿色
        cv::rectangle(annotated,
                       cv::Point(static_cast<int>(t.x1), static_cast<int>(t.y1)),
                       cv::Point(static_cast<int>(t.x2), static_cast<int>(t.y2)),
                       color, 2);

        char label[64];
        auto bit = behaviors.find(t.track_id);
        const char* behavior_label = (bit != behaviors.end())
            ? bit->second.label.c_str() : "detected";
        snprintf(label, sizeof(label), "ID%d %s %.2f", t.track_id, behavior_label, t.confidence);
        cv::putText(annotated, label,
                     cv::Point(static_cast<int>(t.x1), static_cast<int>(t.y1) - 5),
                     cv::FONT_HERSHEY_SIMPLEX, 0.4, color, 1);
    }

    result.frame            = annotated;
    result.tracks           = tracks;
    result.proximity_states = proximity_states;
    result.behaviors        = behaviors;

    // 检查是否有任何人靠近
    for (const auto& kv : proximity_states) {
        if (kv.second.is_close) {
            result.alert_triggered = true;
            break;
        }
    }

    return result;
}

// ================================================================
// 仅画框 (不更新 tracker/proximity/behavior)，ALERT 跳帧复用
// ================================================================

cv::Mat InferenceEngine::drawBoxesOnly(const cv::Mat& frame, const DetectResult& det) {
    cv::Mat annotated(cv::Size(config_.img_size, config_.img_size), CV_8UC3,
                      cv::Scalar(0, 0, 0));

    if (!frame.empty()) {
        cv::Mat display_frame;
        if (frame.cols != config_.img_size || frame.rows != config_.img_size) {
            cv::resize(frame, display_frame, cv::Size(config_.img_size, config_.img_size));
        } else {
            display_frame = frame.clone();
        }
        display_frame.copyTo(annotated);
    }

    // 画检测框 (无需 track_id 和 behavior label，简化为 "detected")
    for (const auto& box : det.boxes) {
        if (box.class_id != 0) continue;  // 只画 person

        cv::Scalar color(0, 255, 0);
        cv::rectangle(annotated,
                       cv::Point(static_cast<int>(box.x1), static_cast<int>(box.y1)),
                       cv::Point(static_cast<int>(box.x2), static_cast<int>(box.y2)),
                       color, 2);

        char label[32];
        snprintf(label, sizeof(label), "person %.2f", box.confidence);
        cv::putText(annotated, label,
                     cv::Point(static_cast<int>(box.x1), static_cast<int>(box.y1) - 5),
                     cv::FONT_HERSHEY_SIMPLEX, 0.4, color, 1);
    }

    return annotated;
}

std::vector<Track> InferenceEngine::convertDetections(const DetectResult& det) {
    std::vector<Track> tracks;
    for (const auto& box : det.boxes) {
        // 只保留 person 类 (COCO class 0)
        if (box.class_id != 0) continue;

        Track t;
        t.x1         = box.x1;
        t.y1         = box.y1;
        t.x2         = box.x2;
        t.y2         = box.y2;
        t.confidence = box.confidence;
        tracks.push_back(t);
    }
    return tracks;
}

} // namespace lpd
