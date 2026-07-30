/**
 * @file mpp_encoder.cpp
 * @brief MPP 硬件编码器实现 — 从 multhread_decode_infer_mulmodel 适配
 *
 * 封装 rk_mpi 编码 API, 支持 BGR→YUV420P (RGA) + H.264/H.265 编码。
 */

#include "mpp_encoder.h"
#include "dma_alloc.h"
#include "im2d.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <thread>
#include <chrono>

#include <opencv2/opencv.hpp>
#include <opencv2/imgproc.hpp>

namespace lpd {

static int align16(int v) {
    return (v + 15) & ~15;
}

class DmaBuffer {
public:
    DmaBuffer() = default;
    ~DmaBuffer() { release(); }

    DmaBuffer(const DmaBuffer&) = delete;
    DmaBuffer& operator=(const DmaBuffer&) = delete;

    bool ensure(size_t bytes) {
        if (bytes == 0) return false;
        if (va_ && size_ >= bytes && handle_ > 0) return true;
        release();

        int ret = dma_buf_alloc(DMA_HEAP_DMA32_UNCACHED_PATH, bytes, &fd_, &va_);
        if (ret < 0 || fd_ < 0 || !va_) {
            fd_ = -1;
            va_ = nullptr;
            size_ = 0;
            return false;
        }

        handle_ = importbuffer_fd(fd_, static_cast<int>(bytes));
        if (handle_ == 0) {
            dma_buf_free(bytes, &fd_, va_);
            fd_ = -1;
            va_ = nullptr;
            size_ = 0;
            return false;
        }

        size_ = bytes;
        return true;
    }

    void release() {
        if (handle_ > 0) {
            releasebuffer_handle(handle_);
            handle_ = 0;
        }
        if (va_ && fd_ >= 0) {
            dma_buf_free(size_, &fd_, va_);
        }
        va_ = nullptr;
        fd_ = -1;
        size_ = 0;
    }

    void* data() { return va_; }
    const void* data() const { return va_; }
    int fd() const { return fd_; }
    rga_buffer_handle_t handle() const { return handle_; }

private:
    int fd_ = -1;
    void* va_ = nullptr;
    size_t size_ = 0;
    rga_buffer_handle_t handle_ = 0;
};

static void copyMatToDmaPadded(const cv::Mat& src, void* dst, int wstride, int channels) {
    auto* out = static_cast<unsigned char*>(dst);
    const size_t row_bytes = static_cast<size_t>(src.cols) * channels;
    const size_t stride_bytes = static_cast<size_t>(wstride) * channels;
    for (int y = 0; y < src.rows; ++y) {
        std::memcpy(out + y * stride_bytes, src.ptr(y), row_bytes);
        if (stride_bytes > row_bytes) {
            std::memset(out + y * stride_bytes + row_bytes, 0, stride_bytes - row_bytes);
        }
    }
}

static void copyDmaPaddedToMat(const void* src, cv::Mat& dst, int wstride, int channels) {
    const auto* in = static_cast<const unsigned char*>(src);
    const size_t row_bytes = static_cast<size_t>(dst.cols) * channels;
    const size_t stride_bytes = static_cast<size_t>(wstride) * channels;
    for (int y = 0; y < dst.rows; ++y) {
        std::memcpy(dst.ptr(y), in + y * stride_bytes, row_bytes);
    }
}

static void copyYuv420PFromDmaToLinear(const void* src,
                                       uint8_t* dst,
                                       int width,
                                       int height,
                                       int y_stride,
                                       int uv_stride) {
    const auto* in = static_cast<const unsigned char*>(src);
    unsigned char* out = dst;

    const size_t y_copy_bytes = static_cast<size_t>(width);
    for (int y = 0; y < height; ++y) {
        std::memcpy(out + static_cast<size_t>(y) * width,
                    in + static_cast<size_t>(y) * y_stride,
                    y_copy_bytes);
    }

    const size_t y_plane_size = static_cast<size_t>(y_stride) * height;
    const int chroma_h = height / 2;
    const int chroma_w = width / 2;
    const size_t uv_copy_bytes = static_cast<size_t>(chroma_w);

    const auto* u_src = in + y_plane_size;
    const auto* v_src = u_src + static_cast<size_t>(uv_stride) * chroma_h;
    auto* u_dst = out + static_cast<size_t>(width) * height;
    auto* v_dst = u_dst + static_cast<size_t>(chroma_w) * chroma_h;

    for (int y = 0; y < chroma_h; ++y) {
        std::memcpy(u_dst + static_cast<size_t>(y) * chroma_w,
                    u_src + static_cast<size_t>(y) * uv_stride,
                    uv_copy_bytes);
        std::memcpy(v_dst + static_cast<size_t>(y) * chroma_w,
                    v_src + static_cast<size_t>(y) * uv_stride,
                    uv_copy_bytes);
    }
}

MppEncoder::MppEncoder() = default;

MppEncoder::~MppEncoder() {
    release();
}

int MppEncoder::init(int width, int height, int fps, int bitrate, int codec) {
    MPP_RET ret = MPP_OK;

    width_   = width;
    height_  = height;
    fps_     = fps;
    bitrate_ = bitrate;

    if (codec == 264) {
        codec_type_ = MPP_VIDEO_CodingAVC;
    } else if (codec == 265) {
        codec_type_ = MPP_VIDEO_CodingHEVC;
    } else {
        fprintf(stderr, "[MppEncoder] unsupported codec: %d\n", codec);
        return -1;
    }

    ret = mpp_create(&ctx_, &mpi_);
    if (ret != MPP_OK) {
        fprintf(stderr, "[MppEncoder] mpp_create failed ret=%d\n", ret);
        return -1;
    }

    ret = mpp_init(ctx_, MPP_CTX_ENC, codec_type_);
    if (ret != MPP_OK) {
        fprintf(stderr, "[MppEncoder] mpp_init failed ret=%d\n", ret);
        mpp_destroy(ctx_);
        ctx_ = nullptr;
        return -1;
    }

    // 编码配置
    ret = mpp_enc_cfg_init(&enc_cfg_);
    if (ret != MPP_OK) { fprintf(stderr, "mpp_enc_cfg_init failed\n"); goto FAIL; }

    ret = mpi_->control(ctx_, MPP_ENC_GET_CFG, enc_cfg_);
    if (ret != MPP_OK) { fprintf(stderr, "get enc cfg failed\n"); goto FAIL; }

    mpp_enc_cfg_set_s32(enc_cfg_, "prep:width",       width);
    mpp_enc_cfg_set_s32(enc_cfg_, "prep:height",      height);
    mpp_enc_cfg_set_s32(enc_cfg_, "prep:hor_stride",  width);
    mpp_enc_cfg_set_s32(enc_cfg_, "prep:ver_stride",  height);
    mpp_enc_cfg_set_s32(enc_cfg_, "prep:format",      MPP_FMT_YUV420P);

    // VBR 码率控制
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:mode",          MPP_ENC_RC_MODE_VBR);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:bps_target",    bitrate);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:bps_max",       bitrate * 2);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:bps_min",       bitrate / 2);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:fps_in_flex",   0);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:fps_in_num",    fps);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:fps_in_denom",  1);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:fps_out_flex",  0);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:fps_out_num",   fps);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:fps_out_denom", 1);
    mpp_enc_cfg_set_s32(enc_cfg_, "rc:gop",           fps);

    // H.264 配置
    if (codec_type_ == MPP_VIDEO_CodingAVC) {
        mpp_enc_cfg_set_s32(enc_cfg_, "codec:type",       MPP_VIDEO_CodingAVC);
        mpp_enc_cfg_set_s32(enc_cfg_, "h264:profile",     66);   // baseline
        mpp_enc_cfg_set_s32(enc_cfg_, "h264:level",       40);
        mpp_enc_cfg_set_s32(enc_cfg_, "h264:cabac_en",    0);
        mpp_enc_cfg_set_s32(enc_cfg_, "h264:qp_init",     26);
        mpp_enc_cfg_set_s32(enc_cfg_, "h264:qp_min",      20);
        mpp_enc_cfg_set_s32(enc_cfg_, "h264:qp_max",      35);
    } else {
        mpp_enc_cfg_set_s32(enc_cfg_, "codec:type",       MPP_VIDEO_CodingHEVC);
        mpp_enc_cfg_set_s32(enc_cfg_, "h265:profile",     1);
        mpp_enc_cfg_set_s32(enc_cfg_, "h265:level",       120);
    }

    ret = mpi_->control(ctx_, MPP_ENC_SET_CFG, enc_cfg_);
    if (ret != MPP_OK) { fprintf(stderr, "set enc cfg failed\n"); goto FAIL; }

    // buffer groups
    ret = mpp_buffer_group_get_internal(&frm_grp_, MPP_BUFFER_TYPE_ION);
    if (ret != MPP_OK) { fprintf(stderr, "frm_grp failed\n"); goto FAIL; }
    ret = mpp_buffer_group_get_internal(&pkt_grp_, MPP_BUFFER_TYPE_ION);
    if (ret != MPP_OK) { fprintf(stderr, "pkt_grp failed\n"); goto FAIL; }

    // 预分配 YUV buffer
    yuv_buffer_size_ = width * height * 3 / 2;
    yuv_buffer_ = static_cast<uint8_t*>(malloc(yuv_buffer_size_));
    if (!yuv_buffer_) {
        fprintf(stderr, "[MppEncoder] YUV buffer alloc failed\n");
        goto FAIL;
    }

    initialized_ = true;
    fprintf(stdout, "[MppEncoder] initialized %dx%d %dfps %dkbps codec=%d\n",
            width, height, fps, bitrate / 1000, codec);
    return 0;

FAIL:
    if (enc_cfg_) { mpp_enc_cfg_deinit(enc_cfg_); enc_cfg_ = nullptr; }
    if (ctx_)     { mpp_destroy(ctx_); ctx_ = nullptr; }
    return -1;
}

int MppEncoder::encodeFrame(uint8_t* bgr_data, int width, int height,
                            uint8_t* packet_data, int* packet_size, int bgr_stride) {
    if (!initialized_) {
        fprintf(stderr, "[MppEncoder] not initialized\n");
        return -1;
    }
    if (width != width_ || height != height_) {
        fprintf(stderr, "[MppEncoder] size mismatch: %dx%d vs %dx%d\n",
                width, height, width_, height_);
        return -1;
    }

    if (!yuv_buffer_ || yuv_buffer_size_ < width * height * 3 / 2) {
        fprintf(stderr, "[MppEncoder] YUV buffer not ready\n");
        return -1;
    }

    bool rga_ok = false;

    // RGA BGR→YUV420P：使用 DMA32 buffer + handle，避免 wrapbuffer_virtualaddr_t
    // 在 RK3588 上触发 RGA_MMU unsupported memory larger than 4G。
    const int src_wstride = align16(width);
    const int dst_y_stride = align16(width);
    const int dst_uv_stride = align16(width / 2);
    const size_t src_bytes = static_cast<size_t>(src_wstride) * height * 3;
    const size_t dst_bytes = static_cast<size_t>(dst_y_stride) * height +
                             static_cast<size_t>(dst_uv_stride) * (height / 2) * 2;

    static thread_local DmaBuffer src_dma;
    static thread_local DmaBuffer dst_dma;

    if (src_dma.ensure(src_bytes) && dst_dma.ensure(dst_bytes)) {
        int row_stride = (bgr_stride > 0) ? bgr_stride : (width * 3);
        cv::Mat bgr(height, width, CV_8UC3, bgr_data, row_stride);
        copyMatToDmaPadded(bgr, src_dma.data(), src_wstride, 3);
        dma_sync_cpu_to_device(src_dma.fd());

        rga_buffer_t src_buf = wrapbuffer_handle_t(
            src_dma.handle(), width, height, src_wstride, height, RK_FORMAT_BGR_888);
        rga_buffer_t dst_buf = wrapbuffer_handle_t(
            dst_dma.handle(), width, height, dst_y_stride, height, RK_FORMAT_YCbCr_420_P);

        IM_STATUS check = imcheck(src_buf, dst_buf, {}, {}, IM_COLOR_SPACE_DEFAULT);
        if (check == IM_STATUS_NOERROR || check == IM_STATUS_SUCCESS) {
            IM_STATUS st = imcvtcolor(src_buf, dst_buf,
                                      RK_FORMAT_BGR_888, RK_FORMAT_YCbCr_420_P,
                                      IM_COLOR_SPACE_DEFAULT);
            rga_ok = (st == IM_STATUS_SUCCESS);
            if (!rga_ok) {
                static int log_count = 0;
                if (log_count++ < 3) {
                    fprintf(stderr, "[MppEncoder] RGA BGR→YUV failed (%d), fallback OpenCV\n", (int)st);
                }
            }
        } else {
            static int check_log_count = 0;
            if (check_log_count++ < 3) {
                fprintf(stderr, "[MppEncoder] RGA BGR→YUV check failed (%d): %s, fallback OpenCV\n",
                        (int)check, imStrError_t(check));
            }
        }

        if (rga_ok) {
            dma_sync_device_to_cpu(dst_dma.fd());
            copyYuv420PFromDmaToLinear(dst_dma.data(), yuv_buffer_, width, height,
                                       dst_y_stride, dst_uv_stride);
        }
    }

    if (!rga_ok) {
        int row_stride = (bgr_stride > 0) ? bgr_stride : (width * 3);
        cv::Mat bgr(height, width, CV_8UC3, bgr_data, row_stride);
        if (!bgr.isContinuous()) bgr = bgr.clone();
        cv::Mat yuv(height * 3 / 2, width, CV_8UC1, yuv_buffer_);
        cv::cvtColor(bgr, yuv, cv::COLOR_BGR2YUV_I420);
    }

    return encodeYuv(yuv_buffer_, yuv_buffer_size_, packet_data, packet_size);
}

int MppEncoder::encodeYuv(uint8_t* yuv_data, int yuv_size,
                          uint8_t* packet_data, int* packet_size) {
    if (!initialized_) return -1;

    MPP_RET ret;
    MppFrame  frame  = nullptr;
    MppPacket packet = nullptr;
    MppBuffer buffer = nullptr;

    ret = mpp_frame_init(&frame);
    if (ret != MPP_OK) return -1;

    int buf_size = width_ * height_ * 3 / 2;
    ret = mpp_buffer_get(frm_grp_, &buffer, buf_size);
    if (ret != MPP_OK) {
        mpp_frame_deinit(&frame);
        return -1;
    }

    void* buf_ptr = mpp_buffer_get_ptr(buffer);
    if (!buf_ptr) {
        mpp_buffer_put(buffer);
        mpp_frame_deinit(&frame);
        return -1;
    }
    memcpy(buf_ptr, yuv_data, yuv_size);

    mpp_frame_set_width(frame, width_);
    mpp_frame_set_height(frame, height_);
    mpp_frame_set_hor_stride(frame, width_);
    mpp_frame_set_ver_stride(frame, height_);
    mpp_frame_set_fmt(frame, MPP_FMT_YUV420P);
    mpp_frame_set_buffer(frame, buffer);
    mpp_frame_set_eos(frame, 0);

    ret = mpi_->encode_put_frame(ctx_, frame);
    if (ret != MPP_OK) {
        fprintf(stderr, "[MppEncoder] encode_put_frame failed ret=%d\n", ret);
        mpp_buffer_put(buffer);
        mpp_frame_deinit(&frame);
        return -1;
    }

    // 轮询获取编码输出 (最多等 50ms)
    const int max_retries = 50;
    for (int r = 0; r < max_retries; r++) {
        ret = mpi_->encode_get_packet(ctx_, &packet);
        if (ret == MPP_OK && packet) break;
        if (ret != MPP_ERR_TIMEOUT) {
            *packet_size = 0;
            mpp_buffer_put(buffer);
            mpp_frame_deinit(&frame);
            return 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    if (ret != MPP_OK || !packet) {
        *packet_size = 0;
        mpp_buffer_put(buffer);
        mpp_frame_deinit(&frame);
        return 0;
    }

    void*   pkt_data = mpp_packet_get_data(packet);
    size_t  pkt_len  = mpp_packet_get_length(packet);

    if (pkt_data && pkt_len > 0) {
        if (packet_data && *packet_size >= static_cast<int>(pkt_len)) {
            memcpy(packet_data, pkt_data, pkt_len);
            *packet_size = static_cast<int>(pkt_len);
        } else {
            *packet_size = 0;
            mpp_packet_deinit(&packet);
            mpp_buffer_put(buffer);
            mpp_frame_deinit(&frame);
            return -1;
        }
    } else {
        *packet_size = 0;
    }

    mpp_packet_deinit(&packet);
    mpp_buffer_put(buffer);
    mpp_frame_deinit(&frame);
    return 0;
}

int MppEncoder::getHeader(uint8_t* header_data, int* header_size) {
    if (!initialized_) return -1;

    MPP_RET ret;
    MppPacket packet = nullptr;

    ret = mpi_->control(ctx_, MPP_ENC_GET_EXTRA_INFO, &packet);
    if (ret != MPP_OK || !packet) {
        fprintf(stderr, "[MppEncoder] get extra info failed ret=%d\n", ret);
        return -1;
    }

    void*  pkt_data = mpp_packet_get_data(packet);
    size_t pkt_len  = mpp_packet_get_length(packet);

    if (pkt_data && pkt_len > 0) {
        if (header_data && *header_size >= static_cast<int>(pkt_len)) {
            memcpy(header_data, pkt_data, pkt_len);
            *header_size = static_cast<int>(pkt_len);
        } else {
            *header_size = 0;
            ret = MPP_NOK;
        }
    } else {
        *header_size = 0;
        ret = MPP_NOK;
    }

    mpp_packet_deinit(&packet);
    return (ret == MPP_OK) ? 0 : -1;
}

void MppEncoder::release() {
    if (enc_cfg_) {
        mpp_enc_cfg_deinit(enc_cfg_);
        enc_cfg_ = nullptr;
    }
    if (frm_grp_) {
        mpp_buffer_group_put(frm_grp_);
        frm_grp_ = nullptr;
    }
    if (pkt_grp_) {
        mpp_buffer_group_put(pkt_grp_);
        pkt_grp_ = nullptr;
    }
    if (ctx_) {
        mpp_destroy(ctx_);
        ctx_ = nullptr;
    }
    if (yuv_buffer_) {
        free(yuv_buffer_);
        yuv_buffer_ = nullptr;
        yuv_buffer_size_ = 0;
    }
    initialized_ = false;
}

} // namespace lpd
