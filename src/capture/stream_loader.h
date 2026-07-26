/**
 * @file stream_loader.h
 * @brief 单路视频流加载器 — FFmpeg 解封装 + MPP 硬件解码
 *
 * 核心流程:
 *   1. avformat_open_input() 打开 RTSP/RTMP/文件
 *   2. av_read_frame() 读取 H264/H265 数据包
 *   3. MPP 硬件解码得到 YUV
 *   4. RGA 硬件转换 BGR (或 OpenCV 回退)
 *   5. 写入 FrameBuffer
 *
 * 参考: demo_multhread_decode_infer_mulmodel/include/stream_loader.h
 */

#ifndef LOW_POWER_STREAM_LOADER_H
#define LOW_POWER_STREAM_LOADER_H

#include "utils/types.h"
#include "utils/frame_buffer.h"
#include "config/app_config.h"

#include <string>
#include <thread>
#include <memory>
#include <atomic>
#include <opencv2/opencv.hpp>

// FFmpeg C API
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/imgutils.h>
}

#include "utils/mpp_decoder.h"

namespace lpd {

class StreamLoader {
public:
    StreamLoader(int channel_id, const AppConfig::CameraConfig& cam_config,
                 FrameBuffer<ChannelFrame>* output_buffer);
    ~StreamLoader();

    /// 禁止拷贝
    StreamLoader(const StreamLoader&) = delete;
    StreamLoader& operator=(const StreamLoader&) = delete;

    /// 打开视频源并初始化解码器
    bool open();

    /// 启动采集线程 (内部调用 runLoop)
    void start();

    /// 停止采集线程
    void stop();

    /// 是否正在运行
    bool isRunning() const { return running_.load(); }

    /// 获取视频信息
    int getWidth()  const { return width_; }
    int getHeight() const { return height_; }
    double getFps() const { return source_fps_; }

private:
    /// 主循环 (运行在独立线程)
    void runLoop();

    /// 初始化 FFmpeg 解封装
    bool initDemuxer();

    /// 初始化 MPP 解码器
    bool initDecoder();

    /// 读取一帧 (解封装 + 解码 + 颜色转换)
    bool readFrame(ChannelFrame& out_frame);

    int channel_id_;
    AppConfig::CameraConfig cam_config_;
    FrameBuffer<ChannelFrame>* output_buffer_;  // 不拥有

    // FFmpeg
    AVFormatContext* fmt_ctx_ = nullptr;
    AVCodecParameters* codec_par_ = nullptr;
    AVBSFContext* bsf_ctx_ = nullptr;
    const AVBitStreamFilter* bsf_ = nullptr;
    int video_stream_idx_ = -1;
    bool got_key_frame_ = false;

    // MPP 解码器
    std::unique_ptr<MppDecoder> decoder_;

    // 状态
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::thread thread_;

    // 视频信息
    int width_ = 0;
    int height_ = 0;
    double source_fps_ = 25.0;
    bool is_local_file_ = false;

    // 帧计数
    int64_t frame_index_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_STREAM_LOADER_H
