#include "capture/local_camera_reader.h"
#include "capture/rga_convert.h"
#include "utils/logger.h"
#include "utils/performance.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <linux/videodev2.h>

namespace lpd {

LocalCameraReader::LocalCameraReader(int channel_id, const AppConfig::CameraConfig& cam_config,
                                     FrameBuffer<ChannelFrame>* output_buffer)
    : channel_id_(channel_id), cam_config_(cam_config), output_buffer_(output_buffer) {
}

LocalCameraReader::~LocalCameraReader() {
    stop();
}

uint32_t LocalCameraReader::pixelFormat() const {
    std::string lower = cam_config_.pixel_format;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    if (lower == "nv12") return V4L2_PIX_FMT_NV12;
    if (lower == "yuyv" || lower == "yuy2") return V4L2_PIX_FMT_YUYV;
    if (lower == "bgr24" || lower == "bgr3") return V4L2_PIX_FMT_BGR24;
    return V4L2_PIX_FMT_NV12;
}

bool LocalCameraReader::openNode(const std::string& node) {
    V4L2CaptureConfig cfg;
    cfg.video_node = node;
    cfg.width = static_cast<uint32_t>(cam_config_.width);
    cfg.height = static_cast<uint32_t>(cam_config_.height);
    cfg.pixel_format = pixelFormat();
    cfg.buffer_count = static_cast<uint32_t>(cam_config_.buffer_count);
    cfg.set_format = cam_config_.set_format;

    LOG_INFO("[LocalCameraReader] ch%d 尝试打开 %s", channel_id_, node.c_str());
    if (capture_.open(cfg) != 0) {
        capture_.close();
        return false;
    }
    if (capture_.start() != 0) {
        capture_.close();
        return false;
    }

    width_ = static_cast<int>(capture_.width());
    height_ = static_cast<int>(capture_.height());
    fps_ = cam_config_.fps > 0 ? cam_config_.fps : 25.0;
    cam_config_.url = node;
    LOG_INFO("[LocalCameraReader] ch%d 已打开 %s %dx%d@%.1ffps format=%s",
             channel_id_, node.c_str(), width_, height_, fps_, cam_config_.pixel_format.c_str());
    return true;
}

bool LocalCameraReader::open() {
    if (!output_buffer_) return false;

    if (openNode(cam_config_.url)) return true;

    if (cam_config_.mode == CaptureMode::MIPI_CAMERA && cam_config_.mipi_fallback) {
        for (const auto& node : cam_config_.fallback_nodes) {
            if (node == cam_config_.url) continue;
            if (openNode(node)) return true;
        }
    }

    LOG_ERROR("[LocalCameraReader] ch%d 打开 V4L2 摄像头失败: %s",
              channel_id_, cam_config_.url.c_str());
    return false;
}

void LocalCameraReader::start() {
    if (running_.load()) return;
    stop_flag_.store(false);
    running_.store(true);
    thread_ = std::thread(&LocalCameraReader::runLoop, this);
}

void LocalCameraReader::stop() {
    stop_flag_.store(true);
    running_.store(false);
    if (thread_.joinable()) thread_.join();
    capture_.close();
}

void LocalCameraReader::runLoop() {
    using namespace std::chrono;
    const int output_w = width_ > 0 ? width_ : cam_config_.width;
    const int output_h = height_ > 0 ? height_ : cam_config_.height;

    if (workspace_.ensure(static_cast<uint32_t>(output_w), static_cast<uint32_t>(output_h)) != 0) {
        LOG_ERROR("[LocalCameraReader] ch%d BGR 工作区准备失败", channel_id_);
        return;
    }

    while (!stop_flag_.load()) {
        ScopedTimer timer([](double ms) {
            StatsCollector::instance().recordCaptureLatency(0, ms);
        });

        CapturedFrame captured;
        int ret = capture_.dequeue(&captured, 100);
        if (ret == 1) continue;
        if (ret < 0) {
            LOG_WARN("[LocalCameraReader] ch%d dequeue 失败", channel_id_);
            continue;
        }

        BgrFrame bgr = workspace_.makeFrame(captured.sequence, captured.timestamp_us);
        bool ok = convertCapturedFrameToBgr(captured, &bgr) == 0;
        if (ok) {
            ok = applyBgrTransform(&bgr, cam_config_.mirror, cam_config_.rotation) == 0;
        }

        if (ok) {
            cv::Mat view(static_cast<int>(bgr.height), static_cast<int>(bgr.width), CV_8UC3,
                         bgr.data, bgr.stride);
            ChannelFrame cf;
            cf.channel_id = channel_id_;
            cf.frame = view.clone();
            cf.timestamp_ms = captured.timestamp_us > 0
                ? captured.timestamp_us / 1000
                : duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
            cf.frame_index = frame_index_++;

            if (!output_buffer_->push(cf, 100)) {
                auto policy = AppConfig::getInstance().recorder_frame_drop;
                if (policy == FrameDropPolicy::DROP_OLDEST) {
                    ChannelFrame old;
                    if (output_buffer_->tryPop(old)) {
                        StatsCollector::instance().recordDroppedFrame();
                    }
                    if (!output_buffer_->push(cf, 100)) {
                        StatsCollector::instance().recordDroppedFrame();
                        LOG_WARN("[LocalCameraReader] ch%d push 超时 (已尝试 drop_oldest)", channel_id_);
                    }
                } else {
                    StatsCollector::instance().recordDroppedFrame();
                    LOG_WARN("[LocalCameraReader] ch%d push 超时", channel_id_);
                }
            }
        } else {
            LOG_WARN("[LocalCameraReader] ch%d 帧转换失败 sequence=%u", channel_id_, captured.sequence);
        }

        if (capture_.requeue(captured.buffer_index) != 0) {
            LOG_WARN("[LocalCameraReader] ch%d requeue 失败 index=%u", channel_id_, captured.buffer_index);
        }
    }

    LOG_INFO("[LocalCameraReader] ch%d 退出", channel_id_);
}

} // namespace lpd
