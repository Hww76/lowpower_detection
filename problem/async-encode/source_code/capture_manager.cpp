/**
 * @file capture_manager.cpp
 * @brief 多路采集管理器实现
 */

#include "capture/capture_manager.h"
#include "capture/stream_loader.h"
#include "capture/file_reader.h"
#include "capture/local_camera_reader.h"
#include "utils/logger.h"

namespace lpd {

CaptureManager::~CaptureManager() {
    stopAll();
}

bool CaptureManager::initialize(const AppConfig& config) {
    const auto& cameras = config.cameras;
    channel_count_ = config.cameraCount();

    if (channel_count_ <= 0) {
        LOG_ERROR("[CaptureManager] 未配置任何摄像头");
        return false;
    }

    channels_.resize(channel_count_);

    for (int i = 0; i < channel_count_; ++i) {
        if (!createChannel(i, cameras[i])) {
            LOG_ERROR("[CaptureManager] 通道 %d 创建失败", i);
            return false;
        }
    }

    LOG_INFO("[CaptureManager] 初始化完成 (%d channels)", channel_count_);
    return true;
}

bool CaptureManager::createChannel(int channel_id, const AppConfig::CameraConfig& cam_cfg) {
    auto& ch = channels_[channel_id];
    ch.config = cam_cfg;

    // 创建 FrameBuffer (有界队列)
    int buf_size = (cam_cfg.fps > 0) ? cam_cfg.fps : 30;
    ch.buffer = std::make_unique<FrameBuffer<ChannelFrame>>(buf_size,
        std::string("ch") + std::to_string(channel_id));

    // 按采集模式创建实现
    if (cam_cfg.mode == CaptureMode::CAMERA) {
        ch.stream_loader = std::make_unique<StreamLoader>(channel_id, cam_cfg, ch.buffer.get());
        if (!ch.stream_loader->open()) {
            LOG_ERROR("[CaptureManager] ch%d StreamLoader 打开失败", channel_id);
            return false;
        }
        ch.width  = ch.stream_loader->getWidth();
        ch.height = ch.stream_loader->getHeight();
        LOG_INFO("[CaptureManager] ch%d CAMERA: %dx%d %s",
                 channel_id, ch.width, ch.height, cam_cfg.url.c_str());
    } else if (cam_cfg.mode == CaptureMode::FILE_MP4) {
        int target_fps = cam_cfg.fps;
        ch.file_reader = std::make_unique<FileReader>(channel_id, cam_cfg.url,
            target_fps, ch.buffer.get(), true);
        if (!ch.file_reader->open()) {
            LOG_ERROR("[CaptureManager] ch%d FileReader 打开失败", channel_id);
            return false;
        }
        ch.width  = ch.file_reader->getWidth();
        ch.height = ch.file_reader->getHeight();
        LOG_INFO("[CaptureManager] ch%d FILE: %dx%d %s",
                 channel_id, ch.width, ch.height, cam_cfg.url.c_str());
    } else {
        ch.local_camera_reader = std::make_unique<LocalCameraReader>(channel_id, cam_cfg, ch.buffer.get());
        if (!ch.local_camera_reader->open()) {
            LOG_ERROR("[CaptureManager] ch%d LocalCameraReader 打开失败", channel_id);
            return false;
        }
        ch.width  = ch.local_camera_reader->getWidth();
        ch.height = ch.local_camera_reader->getHeight();
        LOG_INFO("[CaptureManager] ch%d %s: %dx%d %s format=%s",
                 channel_id, AppConfig::captureModeStr(cam_cfg.mode), ch.width, ch.height,
                 cam_cfg.url.c_str(), cam_cfg.pixel_format.c_str());
    }

    return true;
}

void CaptureManager::startAll() {
    running_.store(true);
    for (auto& ch : channels_) {
        if (ch.stream_loader)
            ch.stream_loader->start();
        else if (ch.file_reader)
            ch.file_reader->start();
        else if (ch.local_camera_reader)
            ch.local_camera_reader->start();
    }
    LOG_INFO("[CaptureManager] 所有采集线程已启动");
}

void CaptureManager::stopAll() {
    running_.store(false);
    for (auto& ch : channels_) {
        if (ch.stream_loader)
            ch.stream_loader->stop();
        else if (ch.file_reader)
            ch.file_reader->stop();
        else if (ch.local_camera_reader)
            ch.local_camera_reader->stop();
        if (ch.buffer)
            ch.buffer->shutdown();
    }
    LOG_INFO("[CaptureManager] 所有采集线程已停止");
}

bool CaptureManager::getFrame(int channel, ChannelFrame& frame, int timeout_ms) {
    if (channel < 0 || channel >= channel_count_) return false;
    auto* buf = channels_[channel].buffer.get();
    return buf && buf->waitAndPop(frame, timeout_ms);
}

bool CaptureManager::tryGetFrame(int channel, ChannelFrame& frame) {
    if (channel < 0 || channel >= channel_count_) return false;
    auto* buf = channels_[channel].buffer.get();
    return buf && buf->tryPop(frame);
}

FrameBuffer<ChannelFrame>* CaptureManager::getBuffer(int channel) {
    if (channel < 0 || channel >= channel_count_) return nullptr;
    return channels_[channel].buffer.get();
}

int CaptureManager::getChannelWidth(int channel) const {
    if (channel < 0 || channel >= channel_count_) return 0;
    return channels_[channel].width;
}

int CaptureManager::getChannelHeight(int channel) const {
    if (channel < 0 || channel >= channel_count_) return 0;
    return channels_[channel].height;
}

} // namespace lpd
