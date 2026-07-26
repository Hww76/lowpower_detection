/**
 * @file recorder.h
 * @brief MP4 录像模块
 *
 * Alert 状态下自动录制片段，退出 Alert 时保存。
 * 使用 OpenCV VideoWriter 实现。
 * 逻辑完全对应 Python modules/recorder.py
 */

#ifndef LOW_POWER_RECORDER_H
#define LOW_POWER_RECORDER_H

#include "config/app_config.h"
#include <opencv2/opencv.hpp>
#include <string>
#include <map>
#include <mutex>
#include <atomic>
#include <cstdint>

namespace lpd {

class Recorder {
public:
    Recorder();
    ~Recorder();

    /// 禁止拷贝
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    /// 初始化 (创建输出目录)
    bool initialize(const AppConfig& config);

    /// 开始录制指定通道的视频
    /// @return true 成功, false 失败 (已录制中则先停止旧的)
    bool start(int channel, int frame_w, int frame_h);

    /// 写入一帧 (BGR 格式)
    void write(int channel, const cv::Mat& frame);

    /// 停止录制，保存文件
    /// @return 保存的 mp4 文件路径 (失败返回空)
    std::string stop(int channel);

    /// 是否正在录制
    bool isRecording(int channel) const;

    /// 停止所有录制
    void stopAll();

private:
    struct RecordContext {
        cv::VideoWriter writer;
        std::string output_path;
        int frame_count = 0;
        int64_t start_time_ms = 0;
    };

    AppConfig config_;
    std::string output_dir_;

    mutable std::mutex mutex_;
    std::map<int, RecordContext> contexts_;
};

} // namespace lpd

#endif // LOW_POWER_RECORDER_H
