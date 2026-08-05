/**
 * @file stream_loader.cpp
 * @brief 单路视频流加载器 — FFmpeg 解封装 + MPP 硬件解码
 *
 * 核心流程:
 *   1. avformat_open_input() → 打开 RTSP/RTMP/V4L2/文件
 *   2. av_read_frame() → 读取 H.264/H.265 数据包
 *   3. MPP 硬件解码 → YUV NV12 帧
 *   4. RGA YUV→BGR 转换 (CPU OpenCV fallback)
 *   5. 写入 FrameBuffer
 *
 * 参考: multhread_decode_infer_mulmodel/lib/stream_loader.cpp
 */

#include "capture/stream_loader.h"
#include "config/app_config.h"
#include "utils/mpp_decoder.h"
#include "utils/rga_helper.h"
#include "utils/logger.h"
#include "utils/performance.h"

#include <chrono>
#include <thread>
#include <cstring>

#include "im2d.h"

extern "C" {
#include <libavutil/imgutils.h>
}

namespace lpd {

StreamLoader::StreamLoader(int channel_id, const AppConfig::CameraConfig& cam_config,
                           FrameBuffer<ChannelFrame>* output_buffer)
    : channel_id_(channel_id), cam_config_(cam_config), output_buffer_(output_buffer) {
}

StreamLoader::~StreamLoader() {
    stop();
}

bool StreamLoader::open() {
    if (!initDemuxer()) {
        LOG_ERROR("[StreamLoader] ch%d demuxer 初始化失败", channel_id_);
        return false;
    }
    if (!initDecoder()) {
        LOG_ERROR("[StreamLoader] ch%d decoder 初始化失败", channel_id_);
        return false;
    }
    LOG_INFO("[StreamLoader] ch%d 已打开 %dx%d@%.1ffps: %s",
             channel_id_, width_, height_, source_fps_, cam_config_.url.c_str());
    return true;
}

void StreamLoader::start() {
    if (running_.load()) return;
    stop_flag_.store(false);
    running_.store(true);
    thread_ = std::thread(&StreamLoader::runLoop, this);
}

void StreamLoader::stop() {
    stop_flag_.store(true);
    running_.store(false);
    if (thread_.joinable()) thread_.join();

    // 清理 FFmpeg
    if (bsf_ctx_)     { av_bsf_free(&bsf_ctx_); bsf_ctx_ = nullptr; }
    if (codec_par_)   { avcodec_parameters_free(&codec_par_); codec_par_ = nullptr; }
    if (fmt_ctx_)     { avformat_close_input(&fmt_ctx_); fmt_ctx_ = nullptr; }

    decoder_.reset();
}

// ================================================================
// MPP 解码回调 (静态/独立函数)
// ================================================================
namespace {
void decoderCallback(void* userdata,
                     int width_stride, int height_stride,
                     int width, int height,
                     int format, int fd, void* data, int id) {
    ScopedTimer timer([](double ms) {
        StatsCollector::instance().recordCaptureLatency(0, ms);
    });

    auto* buf = static_cast<FrameBuffer<ChannelFrame>*>(userdata);
    if (!buf || !data) return;

    uint8_t* base_y = static_cast<uint8_t*>(data);
    uint8_t* base_c = base_y + static_cast<size_t>(width_stride) * height_stride;

    // 提取 Y + UV (NV12 格式: Y plane + interleaved UV)
    size_t yuv_size = static_cast<size_t>(width) * height * 3 / 2;
    std::vector<uint8_t> yuv_data(yuv_size);
    size_t idx = 0;

    for (int i = 0; i < height; i++, base_y += width_stride) {
        memcpy(yuv_data.data() + idx, base_y, width);
        idx += width;
    }
    for (int i = 0; i < height / 2; i++, base_c += width_stride) {
        memcpy(yuv_data.data() + idx, base_c, width);
        idx += width;
    }

    // YUV NV12 → BGR (RGA 优先, CPU fallback)
    cv::Mat bgr(height, width, CV_8UC3);
    if (bgr.empty()) return;

    RgaHelper& rga = RgaHelper::get();
    const size_t bgr_bytes = static_cast<size_t>(width) * height * 3;
    static thread_local RgaDma32Buffer bgr_dma32;
    bool rga_ok = false;

    if (rga.isAvailable() && bgr_dma32.ensure(bgr_bytes)) {
        rga_buffer_t src_buf = wrapbuffer_virtualaddr_t(
            yuv_data.data(), width, height, width, height, RK_FORMAT_YCbCr_420_SP);
        rga_buffer_t dst_buf = wrapbuffer_virtualaddr_t(
            bgr_dma32.data(), width, height, width, height, RK_FORMAT_BGR_888);
        IM_STATUS st = imcvtcolor(src_buf, dst_buf,
                                   RK_FORMAT_YCbCr_420_SP, RK_FORMAT_BGR_888,
                                   IM_COLOR_SPACE_DEFAULT);
        if (st == IM_STATUS_SUCCESS) {
            dma_sync_device_to_cpu(bgr_dma32.fd());
            std::memcpy(bgr.data, bgr_dma32.data(), bgr_bytes);
            rga_ok = true;
        }
    }

    if (!rga_ok) {
        cv::Mat yuv_mat(height + height / 2, width, CV_8UC1, yuv_data.data());
        cv::cvtColor(yuv_mat, bgr, cv::COLOR_YUV2BGR_NV12);
    }

    // 推入 FrameBuffer
    ChannelFrame cf;
    cf.channel_id   = id;
    cf.frame        = std::move(bgr);
    cf.timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    if (!buf->push(cf, 500)) {
        auto policy = AppConfig::getInstance().recorder_frame_drop;
        if (policy == FrameDropPolicy::DROP_OLDEST) {
            ChannelFrame old;
            if (buf->tryPop(old)) {
                StatsCollector::instance().recordDroppedFrame();
            }
            if (!buf->push(cf, 500)) {
                StatsCollector::instance().recordDroppedFrame();
                LOG_WARN("[StreamLoader] ch%d push 超时 (已尝试 drop_oldest)", id);
            }
        } else {
            StatsCollector::instance().recordDroppedFrame();
            LOG_WARN("[StreamLoader] ch%d push 超时", id);
        }
    }
}
} // anonymous namespace

// ================================================================
// 初始化和主循环
// ================================================================

bool StreamLoader::initDemuxer() {
    const std::string& url = cam_config_.url;

    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "rtbufsize", "8192000", 0);
    av_dict_set(&opts, "rtsp_transport", "tcp", 0);
    av_dict_set(&opts, "stimeout", "2000000", 0);
    av_dict_set(&opts, "max_delay", "500000", 0);

    int ret = avformat_open_input(&fmt_ctx_, url.c_str(), nullptr, &opts);
    if (ret < 0) {
        LOG_ERROR("[StreamLoader] ch%d 无法打开输入: %s", channel_id_, url.c_str());
        return false;
    }

    ret = avformat_find_stream_info(fmt_ctx_, nullptr);
    if (ret < 0) {
        LOG_ERROR("[StreamLoader] ch%d 找不到流信息", channel_id_);
        return false;
    }

    av_dump_format(fmt_ctx_, 0, url.c_str(), 0);

    // 查找视频流
    video_stream_idx_ = -1;
    for (unsigned i = 0; i < fmt_ctx_->nb_streams; i++) {
        if (fmt_ctx_->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            width_  = fmt_ctx_->streams[i]->codecpar->width;
            height_ = fmt_ctx_->streams[i]->codecpar->height;
            video_stream_idx_ = static_cast<int>(i);
            break;
        }
    }
    if (video_stream_idx_ < 0) {
        LOG_ERROR("[StreamLoader] ch%d 未找到视频流", channel_id_);
        return false;
    }

    // 源帧率
    AVStream* st = fmt_ctx_->streams[video_stream_idx_];
    double fps = av_q2d(st->avg_frame_rate);
    if (fps <= 0) fps = av_q2d(st->r_frame_rate);
    if (fps <= 0) fps = 25.0;
    source_fps_ = fps;

    // 判断是否本地文件
    is_local_file_ = !(url.rfind("rtsp://", 0) == 0 || url.rfind("rtmp://", 0) == 0);

    // 保存 codec 参数
    codec_par_ = avcodec_parameters_alloc();
    avcodec_parameters_copy(codec_par_, fmt_ctx_->streams[video_stream_idx_]->codecpar);

    LOG_INFO("[StreamLoader] ch%d 视频流 H%d %dx%d %.1ffps",
             channel_id_,
             (codec_par_->codec_id == AV_CODEC_ID_H264) ? 264 : 265,
             width_, height_, source_fps_);

    return true;
}

bool StreamLoader::initDecoder() {
    int codec_type;
    if (codec_par_->codec_id == AV_CODEC_ID_H264) {
        codec_type = 264;
    } else if (codec_par_->codec_id == AV_CODEC_ID_HEVC) {
        codec_type = 265;
    } else {
        LOG_ERROR("[StreamLoader] ch%d 不支持的编码格式: %d", channel_id_, codec_par_->codec_id);
        return false;
    }

    decoder_ = std::make_unique<MppDecoder>();
    int ret = decoder_->init(codec_type, static_cast<int>(source_fps_), output_buffer_, channel_id_);
    if (ret < 0) {
        LOG_ERROR("[StreamLoader] ch%d MPP 解码器初始化失败", channel_id_);
        return false;
    }

    decoder_->setCallback(decoderCallback);

    // H.264 需要 BSF: avcC → Annex B
    if (codec_par_->codec_id == AV_CODEC_ID_H264) {
        bsf_ = av_bsf_get_by_name("h264_mp4toannexb");
        if (!bsf_ || av_bsf_alloc(bsf_, &bsf_ctx_) < 0 ||
            avcodec_parameters_copy(bsf_ctx_->par_in,
                                     fmt_ctx_->streams[video_stream_idx_]->codecpar) < 0) {
            LOG_ERROR("[StreamLoader] ch%d BSF 初始化失败", channel_id_);
            return false;
        }
        bsf_ctx_->time_base_in = fmt_ctx_->streams[video_stream_idx_]->time_base;
        av_bsf_init(bsf_ctx_);
        got_key_frame_ = false;
    }

    LOG_INFO("[StreamLoader] ch%d MPP 解码器已就绪", channel_id_);
    return true;
}

void StreamLoader::runLoop() {
    using namespace std::chrono;

    AVPacket* pkt = av_packet_alloc();
    int eof_retry = 0;
    const int MAX_EOF_RETRY = 10;
    auto frame_interval = milliseconds(static_cast<int64_t>(1000.0 / source_fps_));

    while (!stop_flag_.load()) {
        int ret = av_read_frame(fmt_ctx_, pkt);
        if (ret < 0) {
            eof_retry++;
            if (eof_retry >= MAX_EOF_RETRY) {
                LOG_INFO("[StreamLoader] ch%d EOF, 重新连接...", channel_id_);
                // 重新打开
                stop();
                // 简化重连: 标记退出让上层处理
                break;
            }
            av_packet_unref(pkt);
            std::this_thread::sleep_for(milliseconds(2));
            continue;
        }
        eof_retry = 0;

        if (pkt->stream_index != video_stream_idx_) {
            av_packet_unref(pkt);
            continue;
        }

        // H.264 BSF: avcC → Annex B
        if (bsf_ctx_) {
            ret = av_bsf_send_packet(bsf_ctx_, pkt);
            if (ret < 0) { av_packet_unref(pkt); continue; }
            ret = av_bsf_receive_packet(bsf_ctx_, pkt);
            if (ret < 0) { av_packet_unref(pkt); continue; }
        }

        decoder_->decode(pkt->data, pkt->size, 0);
        av_packet_unref(pkt);

        // 限速 (仅本地文件)
        if (is_local_file_)
            std::this_thread::sleep_for(frame_interval);
    }

    av_packet_free(&pkt);
    LOG_INFO("[StreamLoader] ch%d 退出", channel_id_);
}

} // namespace lpd
