/**
 * @file inference_engine.cpp
 * @brief 推理引擎实现 — 轮询 4 路 FrameBuffer, 编排检测→跟踪→分析
 */

#include "inference/inference_engine.h"
#include "utils/logger.h"
#include <chrono>
#include <thread>

namespace lpd {

InferenceEngine::InferenceEngine() = default;

InferenceEngine::~InferenceEngine() {
    stop();
}

bool InferenceEngine::initialize(const AppConfig& config) {
    config_ = config;

    // 创建 RKNN 检测器 (全局共享)
    detector_ = std::make_unique<RknnDetector>();
    if (!detector_->init(config.model_path, config.npu_core_mask,
                          config.conf_threshold, config.nms_threshold)) {
        LOG_ERROR("[InferenceEngine] RknnDetector 初始化失败");
        return false;
    }

    // 创建线程池 (推理并行用)
    infer_pool_ = std::make_unique<dpool::ThreadPool>(4);

    LOG_INFO("[InferenceEngine] 初始化完成 (model=%s, img_size=%d, conf=%.2f)",
             config.model_path.c_str(), config.img_size, config.conf_threshold);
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
        ctx.tracker   = std::make_unique<Tracker>();
        ProximityMonitor::Config proximity_cfg;
        proximity_cfg.area_ratio_threshold = config_.proximity_area_ratio;
        ctx.proximity = std::make_unique<ProximityMonitor>(proximity_cfg);
        ctx.proximity->setFrameSize(config_.img_size, config_.img_size);  // 640×640
        ctx.behavior  = std::make_unique<BehaviorAnalyzer>();
    }

    stop_flag_.store(false);
    running_.store(true);
    infer_thread_ = std::thread(&InferenceEngine::inferLoop, this);

    LOG_INFO("[InferenceEngine] 推理线程已启动 (%d channels)", n);
}

void InferenceEngine::stop() {
    stop_flag_.store(true);
    running_.store(false);
    if (infer_thread_.joinable()) infer_thread_.join();
    LOG_INFO("[InferenceEngine] 已停止");
}

// ================================================================
// 主循环
// ================================================================

void InferenceEngine::inferLoop() {
    using namespace std::chrono;
    int n = capture_->getChannelCount();

    while (!stop_flag_.load()) {
        bool any_processed = false;

        for (int ch = 0; ch < n; ++ch) {
            ChannelFrame cframe;
            if (!capture_->tryGetFrame(ch, cframe)) continue;
            if (cframe.frame.empty()) continue;

            // 跳帧策略: WATCH 时跳过部分帧 (由 Pipeline 通过 skip 控制)
            // 这里推理引擎不管理跳帧，每帧都处理
            InferResult result = processFrame(cframe);

            // 通知 Pipeline
            if (result_cb_) result_cb_(result);
            any_processed = true;
        }

        if (!any_processed) {
            std::this_thread::sleep_for(milliseconds(5));
        }
    }
}

// ================================================================
// 单帧处理
// ================================================================

InferResult InferenceEngine::processFrame(const ChannelFrame& cframe) {
    InferResult result;
    result.channel_id   = cframe.channel_id;
    result.timestamp_ms = cframe.timestamp_ms;

    int ch = cframe.channel_id;
    if (ch < 0 || ch >= static_cast<int>(channel_ctxs_.size())) return result;

    auto& ctx = channel_ctxs_[ch];

    // Step 1: RGA 预处理 + NPU 推理
    DetectResult det = detector_->infer(cframe.frame);

    // Step 2: 转换检测结果为 Track 格式
    std::vector<Track> detections = convertDetections(det);

    // Step 3: 跟踪
    std::vector<Track> tracks = ctx.tracker->update(detections);

    // Step 4: 靠近判断
    auto proximity_states = ctx.proximity->update(tracks);

    // Step 5: 行为分析
    auto behaviors = ctx.behavior->analyze(tracks, proximity_states);

    // Step 6: 在 640×640 图像上画框
    // 创建一个 640×640 BGR 图像 (模型分辨率)
    cv::Mat annotated(cv::Size(config_.img_size, config_.img_size), CV_8UC3,
                      cv::Scalar(0, 0, 0));

    // 将原帧缩放到 640×640 用于显示
    cv::Mat display_frame;
    if (cframe.frame.cols != config_.img_size ||
        cframe.frame.rows != config_.img_size) {
        cv::resize(cframe.frame, display_frame,
                   cv::Size(config_.img_size, config_.img_size));
    } else {
        display_frame = cframe.frame.clone();
    }
    display_frame.copyTo(annotated);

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
