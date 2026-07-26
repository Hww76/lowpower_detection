/**
 * @file file_reader.h
 * @brief MP4 文件读取器 — 适用于本地视频文件输入
 *
 * 使用 OpenCV VideoCapture 读取本地 MP4 文件。
 * 与 StreamLoader (RTSP/V4L2) 接口一致，均输出 ChannelFrame 到 FrameBuffer。
 *
 * 使用场景:
 *   - 离线测试: 用录制好的 MP4 模拟 4 路摄像头输入
 *   - 回放分析: 对历史录像进行检测分析
 */

#ifndef LOW_POWER_FILE_READER_H
#define LOW_POWER_FILE_READER_H

#include "utils/types.h"
#include "utils/frame_buffer.h"
#include "config/app_config.h"

#include <string>
#include <thread>
#include <atomic>
#include <memory>
#include <opencv2/opencv.hpp>

namespace lpd {

/**
 * MP4 文件读取器
 *
 * 以配置的帧率循环读取 MP4 文件，放入 FrameBuffer。
 * 文件播放完毕后自动循环 (loop=true) 或停止。
 */
class FileReader {
public:
    /**
     * @param channel_id     通道编号
     * @param file_path      MP4 文件路径
     * @param target_fps     目标输出帧率 (0=按文件原始帧率)
     * @param output_buffer  输出缓冲队列
     * @param loop           是否循环播放 (默认 true)
     */
    FileReader(int channel_id, const std::string& file_path,
               int target_fps, FrameBuffer<ChannelFrame>* output_buffer,
               bool loop = true);
    ~FileReader();

    /// 禁止拷贝
    FileReader(const FileReader&) = delete;
    FileReader& operator=(const FileReader&) = delete;

    /// 打开文件并验证
    bool open();

    /// 启动读取线程
    void start();

    /// 停止读取线程
    void stop();

    /// 是否正在运行
    bool isRunning() const { return running_.load(); }

    /// 获取视频信息
    int getWidth()  const { return width_; }
    int getHeight() const { return height_; }
    double getFps() const { return fps_; }

private:
    /// 主循环
    void runLoop();

    int channel_id_;
    std::string file_path_;
    int target_fps_;
    bool loop_;
    FrameBuffer<ChannelFrame>* output_buffer_;  // 不拥有

    cv::VideoCapture cap_;
    int width_ = 0;
    int height_ = 0;
    double fps_ = 25.0;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::thread thread_;
    int64_t frame_index_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_FILE_READER_H
