/**
 * @file recorder.h
 * @brief MP4 录像模块 — MPP H.264 硬编码 + FFmpeg MP4 mux
 *
 * Alert 状态下接收 2×2 合成帧(1280×1080 BGR)，硬件编码保存为 MP4。
 */

#ifndef LOW_POWER_RECORDER_H
#define LOW_POWER_RECORDER_H

#include "config/app_config.h"
#include <opencv2/opencv.hpp>
#include <string>
#include <memory>
#include <atomic>
#include <cstdint>

struct AVFormatContext;
struct AVStream;

#include "utils/mpp_encoder.h"

namespace lpd {

class Recorder {
public:
    Recorder();
    ~Recorder();

    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    /// 初始化 (创建输出目录)
    bool initialize(const AppConfig& config);

    /// 开始录制 2×2 合成视频
    bool start();

    /// 写入一帧合成图像 (1280×1080 BGR)
    void write(const cv::Mat& composite_frame);

    /// 停止录制并保存文件
    /// @return MP4 文件路径
    std::string stop();

    /// 是否正在录制
    bool isRecording() const { return is_recording_; }

    /// 停止所有录制
    void stopAll();

private:
    AppConfig config_;
    std::string output_dir_;

    // MPP 编码器
    std::unique_ptr<MppEncoder> encoder_;

    // FFmpeg muxer
    AVFormatContext* fmt_ctx_ = nullptr;
    AVStream* video_stream_ = nullptr;

    std::string output_path_;
    std::atomic<bool> is_recording_{false};
    int64_t frame_index_ = 0;
    int64_t start_time_ms_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_RECORDER_H
