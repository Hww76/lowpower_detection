/**
 * @file pipeline.cpp
 * @brief Pipeline 全局状态机 + 2×2 合成实现
 *
 * WATCH: 轮询推理结果，检查任意通道是否有人靠近
 * ALERT: RGA 2×2 合成 1280×1080 → MPP 编码 → MP4 录制
 */

#include "pipeline/pipeline.h"
#include "utils/rga_helper.h"
#include "utils/logger.h"
#include "utils/performance.h"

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

    // 1. 采集模块
    capture_ = std::make_unique<CaptureManager>();
    if (!capture_->initialize(config)) {
        LOG_ERROR("CaptureManager 初始化失败");
        return false;
    }
    channel_count_ = capture_->getChannelCount();
    LOG_INFO("  [OK] CaptureManager (%d channels)", channel_count_);

    // 2. 推理模块
    inference_ = std::make_unique<InferenceEngine>();
    if (!inference_->initialize(config)) {
        LOG_ERROR("InferenceEngine 初始化失败");
        return false;
    }
    inference_->setResultCallback([this](const InferResult& r) {
        onInferResult(r);
    });
    LOG_INFO("  [OK] InferenceEngine");

    // 3. 六轴传感器 (陀螺仪晃动检测)
    gyro_reader_ = std::make_unique<GyroReader>();
    {
        GyroReader::Config gyro_cfg;
        gyro_cfg.enabled           = config.gyro_enabled;
        gyro_cfg.shake_threshold_dps = config.gyro_shake_threshold;
        gyro_cfg.shake_confirm_ms  = config.gyro_shake_confirm_ms;
        gyro_cfg.shake_quiet_ms    = config.gyro_shake_quiet_ms;
        gyro_cfg.gyro_device       = config.gyro_device;
        gyro_cfg.misc_device       = config.gyro_misc_device;
        gyro_cfg.calib_sysfs       = config.gyro_calib_sysfs;
        if (!gyro_reader_->initialize(gyro_cfg)) {
            LOG_ERROR("GyroReader 初始化失败");
            return false;
        }
    }
    LOG_INFO("  [OK] GyroReader (enabled=%s)", config.gyro_enabled ? "true" : "false");

    // 4. 录像模块
    recorder_ = std::make_unique<Recorder>();
    if (!recorder_->initialize(config)) {
        LOG_ERROR("Recorder 初始化失败");
        return false;
    }
    LOG_INFO("  [OK] Recorder");

    // 5. 推流模块
    stream_pusher_ = std::make_unique<StreamPusher>();
    if (!stream_pusher_->initialize(config)) {
        LOG_ERROR("StreamPusher 初始化失败");
        return false;
    }
    LOG_INFO("  [OK] StreamPusher");

    // 6. TCP 文件传输服务
    if (config.enable_file_sender) {
        file_sender_ = std::make_unique<FileSender>();
        if (!file_sender_->initialize(config)) {
            LOG_ERROR("FileSender 初始化失败");
            return false;
        }
        LOG_INFO("  [OK] FileSender (port=%d)", config.file_sender_port);
    }

    LOG_INFO("Pipeline 初始化完成");
    return true;
}

void Pipeline::start() {
    running_ = true;
    StatsCollector::instance().enterWatch();  // 初始状态为 WATCH
    stream_pusher_->start();
    capture_->startAll();
    inference_->start(capture_.get());
    if (gyro_reader_) gyro_reader_->start();
    if (file_sender_)  file_sender_->start();
    LOG_INFO("Pipeline 所有子模块已启动");
}

void Pipeline::stop() {
    running_ = false;
    LOG_INFO("Pipeline 停止中...");

    // 1. 如果还在 ALERT, 先退出 (内部调用 file_sender_->sendFile 发送最后的录像)
    if (state_ == PipelineState::ALERT && recorder_ && recorder_->isRecording()) {
        exitAlert();
    }

    // 2. 停采集 (shutdown FrameBuffer → 唤醒阻塞在 waitAndPop 的推理线程)
    if (capture_)       capture_->stopAll();

    // 3. 停推理 (线程已被 FrameBuffer shutdown 唤醒, 可正常 join)
    if (inference_)     inference_->stop();

    // 4. 停陀螺仪
    if (gyro_reader_)   gyro_reader_->stop();

    // 5. 停录像和推流
    if (recorder_)      recorder_->stopAll();
    if (stream_pusher_) stream_pusher_->stop();

    // 6. 最后停 FileSender (发 Bye 通知客户端优雅退出)
    if (file_sender_)   file_sender_->stop();

    LOG_INFO("Pipeline 已停止");
}

void Pipeline::run() {
    while (running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

void Pipeline::printStats() const {
    LOG_INFO("========== Pipeline 统计 ==========");
    LOG_INFO("  Channel count: %d", channel_count_);
    LOG_INFO("  Alert count: %d", alert_count_);
    LOG_INFO("  State: %s", (state_ == PipelineState::WATCH) ? "WATCH" : "ALERT");
    LOG_INFO("====================================");
}

// ================================================================
// 推理结果回调
// ================================================================

void Pipeline::onInferResult(const InferResult& result) {
    int ch = result.channel_id;
    if (ch < 0 || ch >= 4) return;

    infer_result_count_++;
    if (!result.tracks.empty()) track_frame_count_++;
    for (const auto& kv : result.proximity_states) {
        if (kv.second.area_ratio > max_area_ratio_) {
            max_area_ratio_ = kv.second.area_ratio;
        }
        if (kv.second.is_close) {
            close_frame_count_++;
            break;
        }
    }

    // 存储最新帧
    if (!result.frame.empty()) {
        latest_frames_[ch] = result.frame.clone();
        frame_ready_[ch] = true;
    }

    if (state_ == PipelineState::WATCH) {
        // WATCH: 推理引擎已做跳帧，这里每个回调都是有效推理结果
        bool should_alert = result.alert_triggered;
        if (!should_alert && gyro_reader_ && gyro_reader_->isEnabled()) {
            should_alert = gyro_reader_->isShaking();
        }

        if (should_alert) {
            enterAlert();
        }
    } else {
        // ALERT: 每帧都合成+录制 (推理引擎保证每帧都回调)
        auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();

        // 刷新 close 时间戳: 有人靠近 或 陀螺仪仍在晃动 → 维持 ALERT
        bool should_alert = result.alert_triggered;
        if (!should_alert && gyro_reader_ && gyro_reader_->isEnabled()) {
            should_alert = gyro_reader_->isShaking();
        }
        if (should_alert) {
            last_close_time_ms_ = now_ms;
        }

        // 合成并录制
        cv::Mat composite = composeGrid();
        if (!composite.empty() && recorder_->isRecording()) {
            recorder_->write(composite);
        }

        // 检查退出
        if (shouldExitAlert()) {
            exitAlert();
        }
    }
}

// ================================================================
// 状态转换
// ================================================================

void Pipeline::enterAlert() {
    state_ = PipelineState::ALERT;
    alert_count_++;

    // 通知推理引擎切换到 ALERT 跳帧策略
    if (inference_) inference_->setAlertMode(true);
    StatsCollector::instance().enterAlert();

    auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    last_close_time_ms_ = now_ms;

    LOG_INFO("========================================");
    LOG_INFO("WATCH → ALERT (第 %d 次触发)", alert_count_);
    LOG_INFO("开始 2×2 合成录像...");
    LOG_INFO("========================================");

    recorder_->start();
}

void Pipeline::exitAlert() {
    state_ = PipelineState::WATCH;
    last_close_time_ms_ = 0;

    // 通知推理引擎切换回 WATCH 跳帧策略
    if (inference_) inference_->setAlertMode(false);
    StatsCollector::instance().enterWatch();

    std::string saved_path = recorder_->stop();

    // 记录生成的录像文件 (供测试查询)
    if (!saved_path.empty()) {
        alert_files_.push_back(saved_path);
    }

    LOG_INFO("========================================");
    LOG_INFO("ALERT → WATCH");
    LOG_INFO("录像已保存: %s", saved_path.c_str());
    LOG_INFO("========================================");

    // 提交推流任务
    if (!saved_path.empty() && config_.enable_rtmp) {
        StreamTask task;
        task.channel_id = 0;
        task.file_path = saved_path;
        task.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (!stream_pusher_->pushTask(task))
            LOG_WARN("推流任务提交失败");
        else
            LOG_INFO("推流任务已提交: %s", saved_path.c_str());
    }

    // TCP 文件发送 (新增)
    if (!saved_path.empty() && file_sender_ && file_sender_->isRunning()) {
        file_sender_->sendFile(saved_path);
        LOG_INFO("文件发送任务已提交: %s", saved_path.c_str());
    }
}

bool Pipeline::shouldExitAlert() {
    auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    if (last_close_time_ms_ > 0 &&
        (now_ms - last_close_time_ms_) >= config_.alert_hold_time_ms) {
        return true;
    }
    return false;
}

// ================================================================
// 2×2 合成: 640×640×4 → 1280×1080
// ================================================================

cv::Mat Pipeline::composeGrid() {
    const int tile_w = 640;
    const int tile_h = 540;
    const int out_w  = 1280;
    const int out_h  = 1080;

    cv::Mat composite(out_h, out_w, CV_8UC3, cv::Scalar(0, 0, 0));

    RgaHelper& rga = RgaHelper::get();

    for (int i = 0; i < channel_count_; ++i) {
        // 缺失通道填黑色
        cv::Mat src;
        if (frame_ready_[i] && !latest_frames_[i].empty()) {
            src = latest_frames_[i];
        } else {
            src = blackTile(config_.img_size);
        }

        cv::Mat tile(tile_h, tile_w, CV_8UC3);

        // RGA resize 640×640 → 640×540
        bool rga_ok = false;
        if (rga.isAvailable()) {
            rga_ok = rga.resize(src, tile);
        }

        if (!rga_ok) {
            cv::resize(src, tile, cv::Size(tile_w, tile_h));
        }

        // 放入 2×2 网格: row=i/2, col=i%2
        int row = i / 2, col = i % 2;
        int x = col * tile_w, y = row * tile_h;
        tile.copyTo(composite(cv::Rect(x, y, tile_w, tile_h)));
    }

    return composite;
}

cv::Mat Pipeline::blackTile(int size) {
    static cv::Mat black(size, size, CV_8UC3, cv::Scalar(0, 0, 0));
    return black;
}

} // namespace lpd
