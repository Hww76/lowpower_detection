/**
 * @file file_reader.cpp
 * @brief MP4 文件读取器实现 — OpenCV VideoCapture 读取本地 MP4
 */

#include "capture/file_reader.h"
#include "config/app_config.h"
#include "utils/logger.h"
#include "utils/performance.h"
#include <chrono>
#include <thread>

namespace lpd {

FileReader::FileReader(int channel_id, const std::string& file_path,
                       int target_fps, FrameBuffer<ChannelFrame>* output_buffer,
                       bool loop)
    : channel_id_(channel_id), file_path_(file_path),
      target_fps_(target_fps), loop_(loop),
      output_buffer_(output_buffer) {
}

FileReader::~FileReader() {
    stop();
}

bool FileReader::open() {
    cap_.open(file_path_);
    if (!cap_.isOpened()) {
        LOG_ERROR("[FileReader] ch%d 无法打开文件: %s", channel_id_, file_path_.c_str());
        return false;
    }

    width_  = static_cast<int>(cap_.get(cv::CAP_PROP_FRAME_WIDTH));
    height_ = static_cast<int>(cap_.get(cv::CAP_PROP_FRAME_HEIGHT));
    fps_    = cap_.get(cv::CAP_PROP_FPS);
    if (fps_ <= 0) fps_ = 25.0;

    // 如果指定了 target_fps，用它覆盖源帧率
    if (target_fps_ > 0) fps_ = static_cast<double>(target_fps_);

    LOG_INFO("[FileReader] ch%d 已打开 %dx%d@%.1ffps: %s",
             channel_id_, width_, height_, fps_, file_path_.c_str());
    return true;
}

void FileReader::start() {
    if (running_.load()) return;
    stop_flag_.store(false);
    running_.store(true);
    thread_ = std::thread(&FileReader::runLoop, this);
}

void FileReader::stop() {
    stop_flag_.store(true);
    running_.store(false);
    if (thread_.joinable()) thread_.join();
    if (cap_.isOpened()) cap_.release();
}

void FileReader::runLoop() {
    using namespace std::chrono;
    auto frame_interval = milliseconds(static_cast<int64_t>(1000.0 / fps_));
    auto last_frame_time = steady_clock::now();

    while (!stop_flag_.load()) {
        ScopedTimer timer([](double ms) {
            StatsCollector::instance().recordCaptureLatency(0, ms);
        });

        cv::Mat frame;
        if (!cap_.read(frame)) {
            if (loop_) {
                // 文件播完回到开头
                LOG_INFO("[FileReader] ch%d 文件播完, 循环从头播放", channel_id_);
                cap_.set(cv::CAP_PROP_POS_FRAMES, 0);
                continue;
            } else {
                LOG_INFO("[FileReader] ch%d 文件播完, 停止", channel_id_);
                break;
            }
        }

        if (frame.empty()) continue;

        // 帧率控制
        auto now = steady_clock::now();
        auto elapsed = duration_cast<milliseconds>(now - last_frame_time);
        if (elapsed < frame_interval) {
            std::this_thread::sleep_for(frame_interval - elapsed);
        }
        last_frame_time = steady_clock::now();

        ChannelFrame cf;
        cf.channel_id   = channel_id_;
        cf.frame        = frame.clone();
        cf.timestamp_ms = duration_cast<milliseconds>(
            system_clock::now().time_since_epoch()).count();
        cf.frame_index  = frame_index_++;

        if (!output_buffer_->push(cf, 500)) {
            auto policy = AppConfig::getInstance().recorder_frame_drop;
            if (policy == FrameDropPolicy::DROP_OLDEST) {
                ChannelFrame old;
                if (output_buffer_->tryPop(old)) {
                    StatsCollector::instance().recordDroppedFrame();
                }
                if (!output_buffer_->push(cf, 500)) {
                    StatsCollector::instance().recordDroppedFrame();
                    LOG_WARN("[FileReader] ch%d push 超时 (已尝试 drop_oldest)", channel_id_);
                }
            } else {
                StatsCollector::instance().recordDroppedFrame();
                LOG_WARN("[FileReader] ch%d push 超时", channel_id_);
            }
        }
    }

    LOG_INFO("[FileReader] ch%d 退出", channel_id_);
}

} // namespace lpd
