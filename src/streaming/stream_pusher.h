/**
 * @file stream_pusher.h
 * @brief RTMP 推流模块
 *
 * 工作模式:
 *   1. 阻塞等待推流任务 (StreamTask 入队)
 *   2. 读取 MP4 文件 → MPP 硬件编码 → FFmpeg mux → RTMP 推流
 *   3. 推流完毕后回到阻塞等待
 *
 * 与 Inference/Pipeline 解耦: 仅通过 FrameBuffer<StreamTask> 通信。
 */

#ifndef LOW_POWER_STREAM_PUSHER_H
#define LOW_POWER_STREAM_PUSHER_H

#include "config/app_config.h"
#include "utils/types.h"
#include "utils/frame_buffer.h"

#include <memory>
#include <thread>
#include <atomic>
#include <string>

// FFmpeg
extern "C" {
#include <libavformat/avformat.h>
}

#include "utils/mpp_encoder.h"

namespace lpd {

class StreamPusher {
public:
    StreamPusher();
    ~StreamPusher();

    /// 禁止拷贝
    StreamPusher(const StreamPusher&) = delete;
    StreamPusher& operator=(const StreamPusher&) = delete;

    /// 初始化
    bool initialize(const AppConfig& config);

    /// 启动推流线程
    void start();

    /// 停止推流线程
    void stop();

    /// 提交推流任务 (Pipeline 调用)
    /// @return true 成功入队, false 队列已满或已停止
    bool pushTask(const StreamTask& task, int timeout_ms = 5000);

    /// 是否正在运行
    bool isRunning() const { return running_.load(); }

private:
    /// 推流主循环
    void pushLoop();

    /// 推送单个文件
    bool pushFile(const StreamTask& task);

    /// 初始化 MPP 编码器
    bool initEncoder();

    /// 初始化 FFmpeg 输出
    bool initOutput();

    /// 编码一帧 BGR 并写入
    bool encodeAndWrite(const cv::Mat& frame, int64_t pts);

    AppConfig config_;

    // 任务队列 (其他模块写入, 本模块读取)
    std::unique_ptr<FrameBuffer<StreamTask>> task_queue_;

    // 推流线程
    std::thread push_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};

    // MPP 编码器
    std::unique_ptr<MppEncoder> encoder_;

    // FFmpeg 输出上下文
    AVFormatContext* fmt_ctx_ = nullptr;
    AVStream* video_stream_ = nullptr;

    int64_t frame_index_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_STREAM_PUSHER_H
