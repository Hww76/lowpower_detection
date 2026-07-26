/**
 * @file recorder.cpp
 * @brief 录像模块 — MPP H.264 硬编码 + FFmpeg MP4 mux
 *
 * ALERT 时接收 1280×1080 合成帧，硬件编码保存为 MP4。
 */

#include "recording/recorder.h"
#include "utils/mpp_encoder.h"
#include "utils/logger.h"

#include <cstdio>
#include <cstring>
#include <chrono>
#include <sys/stat.h>
#include <sys/types.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
}

namespace lpd {

Recorder::Recorder() = default;

Recorder::~Recorder() {
    stop();
}

bool Recorder::initialize(const AppConfig& config) {
    config_ = config;
    output_dir_ = config.output_dir;

    // 创建输出目录
    struct stat st;
    if (stat(output_dir_.c_str(), &st) != 0) {
#ifdef _WIN32
        mkdir(output_dir_.c_str());
#else
        mkdir(output_dir_.c_str(), 0755);
#endif
    }

    LOG_INFO("[Recorder] 初始化完成, 输出目录: %s", output_dir_.c_str());
    return true;
}

bool Recorder::start() {
    if (is_recording_) {
        LOG_WARN("[Recorder] 已在录制中");
        return false;
    }

    int w = config_.output_width;   // 1280
    int h = config_.output_height;  // 1080
    int fps = config_.output_fps;

    // 生成文件名: clips/alert_YYYYMMDD_HHMMSS.mp4
    auto now = std::chrono::system_clock::now();
    auto time_t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &time_t);
#else
    localtime_r(&time_t, &tm_buf);
#endif
    char filename[128];
    snprintf(filename, sizeof(filename), "%s/alert_%04d%02d%02d_%02d%02d%02d.mp4",
             output_dir_.c_str(),
             tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
             tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
    output_path_ = filename;

    // 初始化 MPP 编码器
    encoder_ = std::make_unique<MppEncoder>();
    if (encoder_->init(w, h, fps, config_.stream_bitrate, 264) < 0) {
        LOG_ERROR("[Recorder] MPP 编码器初始化失败");
        encoder_.reset();
        return false;
    }

    // 初始化 FFmpeg MP4 muxer
    avformat_alloc_output_context2(&fmt_ctx_, nullptr, "mp4", output_path_.c_str());
    if (!fmt_ctx_) {
        LOG_ERROR("[Recorder] 创建 MP4 输出上下文失败");
        encoder_.reset();
        return false;
    }

    AVStream* stream = avformat_new_stream(fmt_ctx_, nullptr);
    if (!stream) {
        LOG_ERROR("[Recorder] 创建视频流失败");
        avformat_free_context(fmt_ctx_);
        fmt_ctx_ = nullptr;
        encoder_.reset();
        return false;
    }
    stream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    stream->codecpar->codec_id   = AV_CODEC_ID_H264;
    stream->codecpar->width      = w;
    stream->codecpar->height     = h;
    stream->time_base            = {1, fps * 1000};
    video_stream_ = stream;

    // 获取 MPP 编码器 extradata (SPS/PPS)
    uint8_t header[1024];
    int header_size = sizeof(header);
    if (encoder_->getHeader(header, &header_size) == 0 && header_size > 0) {
        stream->codecpar->extradata = static_cast<uint8_t*>(av_mallocz(header_size + AV_INPUT_BUFFER_PADDING_SIZE));
        memcpy(stream->codecpar->extradata, header, header_size);
        stream->codecpar->extradata_size = header_size;
    }

    if (!(fmt_ctx_->oformat->flags & AVFMT_NOFILE)) {
        if (avio_open(&fmt_ctx_->pb, output_path_.c_str(), AVIO_FLAG_WRITE) < 0) {
            LOG_ERROR("[Recorder] 无法打开输出文件: %s", output_path_.c_str());
            avformat_free_context(fmt_ctx_);
            fmt_ctx_ = nullptr;
            encoder_.reset();
            return false;
        }
    }

    if (avformat_write_header(fmt_ctx_, nullptr) < 0) {
        LOG_ERROR("[Recorder] 写 MP4 头失败");
        avio_closep(&fmt_ctx_->pb);
        avformat_free_context(fmt_ctx_);
        fmt_ctx_ = nullptr;
        encoder_.reset();
        return false;
    }

    is_recording_ = true;
    frame_index_ = 0;
    start_time_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()).count();

    LOG_INFO("[Recorder] 开始录制: %s (%dx%d %dfps)", output_path_.c_str(), w, h, fps);
    return true;
}

void Recorder::write(const cv::Mat& composite_frame) {
    if (!is_recording_ || !encoder_ || !fmt_ctx_ || composite_frame.empty()) return;

    int w = config_.output_width;
    int h = config_.output_height;

    // 如果需要 resize
    cv::Mat frame_to_encode;
    if (composite_frame.cols != w || composite_frame.rows != h) {
        cv::resize(composite_frame, frame_to_encode, cv::Size(w, h));
    } else {
        frame_to_encode = composite_frame;
    }

    // MPP 编码
    uint8_t pkt_buf[1024 * 1024];  // 1MB
    int pkt_size = sizeof(pkt_buf);
    int ret = encoder_->encodeFrame(frame_to_encode.data, w, h, pkt_buf, &pkt_size);

    if (ret == 0 && pkt_size > 0) {
        // 包装为 AVPacket 并写入 MP4
        AVPacket pkt;
        av_init_packet(&pkt);
        pkt.data         = pkt_buf;
        pkt.size         = pkt_size;
        pkt.stream_index = video_stream_->index;
        pkt.pts          = frame_index_ * (1000 / config_.output_fps);
        pkt.dts          = pkt.pts;
        pkt.duration     = 1000 / config_.output_fps;

        av_packet_rescale_ts(&pkt, {1, 1000}, video_stream_->time_base);
        av_interleaved_write_frame(fmt_ctx_, &pkt);
        frame_index_++;
    }
}

std::string Recorder::stop() {
    if (!is_recording_) return "";

    // 释放 MPP 编码器 (内部会刷新缓冲区)
    encoder_.reset();

    // 关闭 FFmpeg muxer
    if (fmt_ctx_) {
        av_write_trailer(fmt_ctx_);
        if (!(fmt_ctx_->oformat->flags & AVFMT_NOFILE))
            avio_closep(&fmt_ctx_->pb);
        avformat_free_context(fmt_ctx_);
        fmt_ctx_ = nullptr;
    }

    is_recording_ = false;
    std::string path = output_path_;
    LOG_INFO("[Recorder] 录制完成: %s (%lld frames)", path.c_str(), (long long)frame_index_);
    output_path_.clear();
    return path;
}

bool Recorder::isRecording() const {
    return is_recording_;
}

void Recorder::stopAll() {
    if (is_recording_) stop();
}

} // namespace lpd
