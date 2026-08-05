/**
 * @file capture_manager.h
 * @brief 多路采集管理器 — 统一管理 camera 模式和 file 模式
 *
 * 根据每路 CameraConfig.mode 自动选择:
 *   - CAMERA  → StreamLoader (FFmpeg + MPP 解码)
 *   - FILE_MP4 → FileReader (OpenCV VideoCapture)
 *
 * 两种模式对外接口一致: 均输出 ChannelFrame 到独立 FrameBuffer。
 */

#ifndef LOW_POWER_CAPTURE_MANAGER_H
#define LOW_POWER_CAPTURE_MANAGER_H

#include "config/app_config.h"
#include "utils/types.h"
#include "utils/frame_buffer.h"

#include <vector>
#include <thread>
#include <memory>
#include <string>
#include <atomic>

#include "capture/stream_loader.h"
#include "capture/file_reader.h"
#include "capture/local_camera_reader.h"

namespace lpd {

class CaptureManager {
public:
    CaptureManager() = default;
    ~CaptureManager();

    /// 禁用拷贝
    CaptureManager(const CaptureManager&) = delete;
    CaptureManager& operator=(const CaptureManager&) = delete;

    /// 根据配置初始化 (为每路创建对应的采集器 + FrameBuffer)
    /// CAMERA 模式 → StreamLoader, FILE_MP4 模式 → FileReader
    bool initialize(const AppConfig& config);

    /// 启动所有采集线程
    void startAll();

    /// 停止所有采集线程
    void stopAll();

    /// 获取指定通道的最新帧 (阻塞)
    /// @return true 成功, false 已停止
    bool getFrame(int channel, ChannelFrame& frame, int timeout_ms = 1000);

    /// 非阻塞尝试获取
    bool tryGetFrame(int channel, ChannelFrame& frame);

    /// 获取通道数
    int getChannelCount() const { return channel_count_; }

    /// 获取指定通道的 Buffer (供推理模块直接访问)
    FrameBuffer<ChannelFrame>* getBuffer(int channel);

    /// 获取指定通道的视频信息
    int getChannelWidth(int channel) const;
    int getChannelHeight(int channel) const;

    /// 是否全部正常
    bool isRunning() const { return running_.load(); }

private:
    /// 为单个通道创建采集器
    bool createChannel(int channel_id, const AppConfig::CameraConfig& cam_cfg);

    int channel_count_ = 0;
    std::atomic<bool> running_{false};

    struct ChannelContext {
        AppConfig::CameraConfig config;
        std::unique_ptr<FrameBuffer<ChannelFrame>> buffer;
        std::thread thread;

        // 多种实现三选一 (其他为 nullptr)
        std::unique_ptr<StreamLoader>      stream_loader;        // CAMERA/STREAM 模式
        std::unique_ptr<FileReader>        file_reader;          // FILE_MP4 模式
        std::unique_ptr<LocalCameraReader> local_camera_reader;  // MIPI/USB V4L2 模式

        int width = 0;
        int height = 0;
    };
    std::vector<ChannelContext> channels_;
};

} // namespace lpd

#endif // LOW_POWER_CAPTURE_MANAGER_H
