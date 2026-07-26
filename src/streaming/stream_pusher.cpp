/**
 * @file stream_pusher.cpp
 * @brief RTMP 推流模块 — 推送已保存的 MP4 文件到 RTMP 服务器
 *
 * 阻塞等待推流任务，收到后读取 MP4 并推送。
 */

#include "streaming/stream_pusher.h"
#include "utils/logger.h"

#include <chrono>
#include <thread>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavformat/avformat.h>
}

namespace lpd {

StreamPusher::StreamPusher() {
    task_queue_ = std::make_unique<FrameBuffer<StreamTask>>(16, "push_queue");
}

StreamPusher::~StreamPusher() {
    stop();
}

bool StreamPusher::initialize(const AppConfig& config) {
    config_ = config;
    LOG_INFO("[StreamPusher] 初始化完成, RTMP: %s", config_.rtmp_url.c_str());
    return true;
}

void StreamPusher::start() {
    stop_flag_.store(false);
    running_.store(true);
    push_thread_ = std::thread(&StreamPusher::pushLoop, this);
    LOG_INFO("[StreamPusher] 推流线程已启动");
}

void StreamPusher::stop() {
    stop_flag_.store(true);
    if (task_queue_) task_queue_->shutdown();
    running_.store(false);
    if (push_thread_.joinable()) push_thread_.join();
    LOG_INFO("[StreamPusher] 已停止");
}

bool StreamPusher::pushTask(const StreamTask& task, int timeout_ms) {
    return task_queue_ && task_queue_->push(task, timeout_ms);
}

void StreamPusher::pushLoop() {
    while (!stop_flag_.load()) {
        StreamTask task;
        if (!task_queue_->waitAndPop(task, 1000)) continue;

        LOG_INFO("[StreamPusher] 收到推流任务: %s → %s",
                 task.file_path.c_str(), config_.rtmp_url.c_str());

        pushFile(task);
    }
}

bool StreamPusher::pushFile(const StreamTask& task) {
    AVFormatContext* in_fmt = nullptr;
    AVFormatContext* out_fmt = nullptr;
    int ret;

    // 打开输入 MP4
    ret = avformat_open_input(&in_fmt, task.file_path.c_str(), nullptr, nullptr);
    if (ret < 0) {
        LOG_ERROR("[StreamPusher] 无法打开输入文件: %s", task.file_path.c_str());
        return false;
    }

    ret = avformat_find_stream_info(in_fmt, nullptr);
    if (ret < 0) {
        LOG_ERROR("[StreamPusher] 找不到流信息");
        avformat_close_input(&in_fmt);
        return false;
    }

    // 打开 RTMP 输出
    ret = avformat_alloc_output_context2(&out_fmt, nullptr, "flv", config_.rtmp_url.c_str());
    if (!out_fmt) {
        LOG_ERROR("[StreamPusher] 创建 RTMP 输出失败");
        avformat_close_input(&in_fmt);
        return false;
    }

    // 复制流
    int video_idx = -1;
    for (unsigned i = 0; i < in_fmt->nb_streams; i++) {
        if (in_fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            AVStream* in_st = in_fmt->streams[i];
            AVStream* out_st = avformat_new_stream(out_fmt, nullptr);
            if (!out_st) continue;
            avcodec_parameters_copy(out_st->codecpar, in_st->codecpar);
            out_st->codecpar->codec_tag = 0;
            out_st->time_base = in_st->time_base;
            video_idx = static_cast<int>(i);
            break;
        }
    }

    if (video_idx < 0) {
        LOG_ERROR("[StreamPusher] 未找到视频流");
        avformat_free_context(out_fmt);
        avformat_close_input(&in_fmt);
        return false;
    }

    // 打开 RTMP 输出
    if (!(out_fmt->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&out_fmt->pb, config_.rtmp_url.c_str(), AVIO_FLAG_WRITE);
        if (ret < 0) {
            LOG_ERROR("[StreamPusher] 无法连接 RTMP: %s", config_.rtmp_url.c_str());
            avformat_free_context(out_fmt);
            avformat_close_input(&in_fmt);
            return false;
        }
    }

    ret = avformat_write_header(out_fmt, nullptr);
    if (ret < 0) {
        LOG_ERROR("[StreamPusher] 写 RTMP 头失败");
        avio_closep(&out_fmt->pb);
        avformat_free_context(out_fmt);
        avformat_close_input(&in_fmt);
        return false;
    }

    // 逐包复制
    AVPacket pkt;
    av_init_packet(&pkt);
    int frame_count = 0;
    while (av_read_frame(in_fmt, &pkt) >= 0) {
        if (pkt.stream_index == video_idx) {
            av_packet_rescale_ts(&pkt, in_fmt->streams[video_idx]->time_base,
                                  out_fmt->streams[0]->time_base);
            pkt.stream_index = 0;
            av_interleaved_write_frame(out_fmt, &pkt);
            frame_count++;
        }
        av_packet_unref(&pkt);

        if (stop_flag_.load()) break;
    }

    // 清理
    av_write_trailer(out_fmt);
    if (!(out_fmt->oformat->flags & AVFMT_NOFILE))
        avio_closep(&out_fmt->pb);
    avformat_free_context(out_fmt);
    avformat_close_input(&in_fmt);

    LOG_INFO("[StreamPusher] 推流完成: %s (%d frames)", task.file_path.c_str(), frame_count);
    return true;
}

bool StreamPusher::initEncoder() {
    // MPP 编码器初始化 (预留，当前推流直接复制已有 MP4 的码流)
    return true;
}

bool StreamPusher::initOutput() {
    return true;
}

bool StreamPusher::encodeAndWrite(const cv::Mat&, int64_t) {
    return true;
}

} // namespace lpd
