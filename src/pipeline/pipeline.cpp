/**
 * @file pipeline.cpp
 * @brief Pipeline 状态机实现
 */

#include "pipeline/pipeline.h"
#include "utils/logger.h"
#include <chrono>
#include <sys/stat.h>

namespace lpd {

Pipeline::Pipeline() = default;

Pipeline::~Pipeline() {
    stop();
}

bool Pipeline::initialize(const AppConfig& config) {
    config_ = config;
    LOG_INFO("Pipeline 初始化中...");

    // 1. 采集模块 (支持 camera + file 双模式)
    capture_ = std::make_unique<CaptureManager>();
    if (!capture_->initialize(config)) {
        LOG_ERROR("CaptureManager 初始化失败");
        return false;
    }
    LOG_INFO("  [OK] CaptureManager (%d channels)", capture_->getChannelCount());

    // 2. 推理模块
    inference_ = std::make_unique<InferenceEngine>();
    if (!inference_->initialize(config)) {
        LOG_ERROR("InferenceEngine 初始化失败");
        return false;
    }
    inference_->setAlertCallback([this](int ch, bool enter) {
        if (enter) LOG_INFO("  [Callback] channel=%d ALERT 触发", ch);
    });
    inference_->setRecordFrameCallback([this](int ch, const cv::Mat& frame) {
        if (recorder_ && recorder_->isRecording(ch))
            recorder_->write(ch, frame);
    });
    inference_->setResultCallback([this](const InferResult& r) {
        onInferResult(r);
    });
    LOG_INFO("  [OK] InferenceEngine");

    // 3. 录像模块
    recorder_ = std::make_unique<Recorder>();
    if (!recorder_->initialize(config)) {
        LOG_ERROR("Recorder 初始化失败");
        return false;
    }
    LOG_INFO("  [OK] Recorder");

    // 4. 推流模块
    stream_pusher_ = std::make_unique<StreamPusher>();
    if (!stream_pusher_->initialize(config)) {
        LOG_ERROR("StreamPusher 初始化失败");
        return false;
    }
    LOG_INFO("  [OK] StreamPusher");

    // 5. 初始化每路状态
    for (int i = 0; i < 4; ++i)
        channel_states_[i] = ChannelPipelineState{};

    LOG_INFO("Pipeline 初始化完成");
    return true;
}

void Pipeline::start() {
    running_ = true;
    stream_pusher_->start();    // 推流线程 (阻塞等待任务)
    capture_->startAll();       // 采集线程
    inference_->start(capture_.get());  // 推理线程
    LOG_INFO("Pipeline 所有子模块已启动 (共 %d 路)", config_.cameraCount());
}

void Pipeline::stop() {
    running_ = false;
    LOG_INFO("Pipeline 停止中...");
    if (inference_)       inference_->stop();
    if (capture_)         capture_->stopAll();
    if (recorder_)        recorder_->stopAll();
    if (stream_pusher_)   stream_pusher_->stop();
    LOG_INFO("Pipeline 已停止");
}

void Pipeline::run() {
    if (!running_) {
        LOG_WARN("Pipeline 未启动, 先调用 start()");
        return;
    }
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

void Pipeline::onInferResult(const InferResult& result) {
    int ch = result.channel_id;
    if (ch < 0 || ch >= 4) return;

    auto& cs = channel_states_[ch];
    if (cs.state == PipelineState::WATCH)
        handleWatch(ch, result);
    else
        handleAlert(ch, result);
}

void Pipeline::handleWatch(int channel, const InferResult& result) {
    auto& cs = channel_states_[channel];
    cs.last_detections = result.tracks;

    bool any_close = false;
    for (const auto& kv : result.proximity_states) {
        if (kv.second.is_close) { any_close = true; break; }
    }

    if (any_close) {
        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        float cooldown_ms = config_.alert_cooldown_sec * 1000.0f;
        if (now - cs.last_alert_end_time_ms > cooldown_ms) {
            enterAlert(channel, result);
        }
    }
}

void Pipeline::handleAlert(int channel, const InferResult& result) {
    auto& cs = channel_states_[channel];

    bool any_close = false;
    for (const auto& kv : result.proximity_states) {
        if (kv.second.is_close) { any_close = true; break; }
    }

    if (any_close)
        cs.alert_exit_counter = 0;
    else {
        cs.alert_exit_counter++;
        if (cs.alert_exit_counter >= config_.alert_hold_frames)
            exitAlert(channel, result);
    }
}

void Pipeline::enterAlert(int channel, const InferResult& result) {
    auto& cs = channel_states_[channel];
    cs.state = PipelineState::ALERT;
    cs.alert_exit_counter = 0;
    cs.alert_count++;

    LOG_INFO("========================================");
    LOG_INFO("[CH%d] WATCH → ALERT (第 %d 次触发)", channel, cs.alert_count);
    LOG_INFO("[CH%d] 开始录像...", channel);
    LOG_INFO("========================================");

    int w = config_.output_width;
    int h = config_.output_height;
    if (w <= 0 || h <= 0) {
        w = result.frame.cols;
        h = result.frame.rows;
    }
    recorder_->start(channel, w, h);
    recorder_->write(channel, result.frame);
}

void Pipeline::exitAlert(int channel, const InferResult& result) {
    auto& cs = channel_states_[channel];
    cs.state = PipelineState::WATCH;
    cs.last_alert_end_time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    std::string saved_path = recorder_->stop(channel);

    LOG_INFO("========================================");
    LOG_INFO("[CH%d] ALERT → WATCH", channel);
    LOG_INFO("[CH%d] 录像已保存: %s", channel, saved_path.c_str());
    LOG_INFO("[CH%d] 冷却 %.1fs", channel, config_.alert_cooldown_sec);
    LOG_INFO("========================================");

    // 提交推流任务
    if (!saved_path.empty() && config_.enable_rtmp) {
        StreamTask task;
        task.channel_id = channel;
        task.file_path = saved_path;
        task.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (!stream_pusher_->pushTask(task))
            LOG_WARN("[CH%d] 推流任务提交失败 (队列满)", channel);
        else
            LOG_INFO("[CH%d] 推流任务已提交: %s", channel, saved_path.c_str());
    }
}

void Pipeline::printStats() const {
    LOG_INFO("========== Pipeline 统计 ==========");
    int n = capture_ ? capture_->getChannelCount() : 0;
    for (int i = 0; i < n; ++i)
        LOG_INFO("  Channel %d: alert_count=%d", i, channel_states_[i].alert_count);
    LOG_INFO("====================================");
}

} // namespace lpd
