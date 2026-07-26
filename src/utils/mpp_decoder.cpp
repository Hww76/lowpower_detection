/**
 * @file mpp_decoder.cpp
 * @brief MPP 硬件解码器实现 — 从 multhread_decode_infer_mulmodel 适配
 *
 * 封装 rk_mpi 解码 API：
 *   rk_mpi_init → rk_mpi_decode_put_packet → rk_mpi_decode_get_frame
 */

#include "mpp_decoder.h"
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace lpd {

// 内部解码循环状态
struct MpiDecLoopData {
    MppCtx          ctx = nullptr;
    MppApi*         mpi = nullptr;
    RK_U32          eos = 0;
    MppBufferGroup  frm_grp = nullptr;
    MppBufferGroup  pkt_grp = nullptr;
    MppPacket       packet = nullptr;
    MppFrame        frame = nullptr;
    size_t          max_usage = 0;
};

MppDecoder::MppDecoder() = default;

MppDecoder::~MppDecoder() {
    std::lock_guard<std::mutex> lock(mutex_);

    // 释放 MPP 解码状态
    // 注意：loop_data 需要作为成员变量管理
    if (ctx_) {
        mpp_destroy(ctx_);
        ctx_ = nullptr;
    }
}

int MppDecoder::init(int codec_type, int fps, void* userdata, int id) {
    std::lock_guard<std::mutex> lock(mutex_);

    id_ = id;
    userdata_ = userdata;
    fps_ = fps;

    if (codec_type == 264) {
        codec_type_ = MPP_VIDEO_CodingAVC;
    } else if (codec_type == 265) {
        codec_type_ = MPP_VIDEO_CodingHEVC;
    } else {
        fprintf(stderr, "[MppDecoder] unsupported codec_type %d\n", codec_type);
        return -1;
    }

    MPP_RET ret = mpp_create(&ctx_, &mpi_);
    if (MPP_OK != ret) {
        fprintf(stderr, "[MppDecoder] mpp_create failed ret=%d\n", ret);
        return -1;
    }

    ret = mpp_init(ctx_, MPP_CTX_DEC, codec_type_);
    if (MPP_OK != ret) {
        fprintf(stderr, "[MppDecoder] mpp_init failed ret=%d\n", ret);
        mpp_destroy(ctx_);
        ctx_ = nullptr;
        return -1;
    }

    // 配置 split_parse
    MppDecCfg cfg = nullptr;
    mpp_dec_cfg_init(&cfg);
    ret = mpi_->control(ctx_, MPP_DEC_GET_CFG, cfg);
    if (ret) {
        fprintf(stderr, "[MppDecoder] get decoder cfg failed ret=%d\n", ret);
        mpp_dec_cfg_deinit(cfg);
        return -1;
    }

    ret = mpp_dec_cfg_set_u32(cfg, "base:split_parse", need_split_);
    if (ret) {
        fprintf(stderr, "[MppDecoder] set split_parse failed ret=%d\n", ret);
        mpp_dec_cfg_deinit(cfg);
        return -1;
    }

    ret = mpi_->control(ctx_, MPP_DEC_SET_CFG, cfg);
    if (ret) {
        fprintf(stderr, "[MppDecoder] set cfg failed ret=%d\n", ret);
        mpp_dec_cfg_deinit(cfg);
        return -1;
    }
    mpp_dec_cfg_deinit(cfg);

    fprintf(stdout, "[MppDecoder] ch%d initialized, codec=%s\n",
            id_, (codec_type_ == MPP_VIDEO_CodingAVC) ? "H264" : "H265");
    return 0;
}

int MppDecoder::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mpi_ && ctx_) {
        mpi_->reset(ctx_);
    }
    return 0;
}

int MppDecoder::setCallback(MppDecodeCallback callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    callback_ = std::move(callback);
    return 0;
}

int MppDecoder::decode(uint8_t* pkt_data, int pkt_size, int pkt_eos) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (!ctx_ || !mpi_) {
        fprintf(stderr, "[MppDecoder] not initialized\n");
        return -1;
    }

    MPP_RET ret = MPP_OK;
    MppPacket packet = nullptr;
    MppFrame  frame  = nullptr;
    RK_U32    pkt_done = 0;
    int       got_frames = 0;

    // 创建 packet
    ret = mpp_packet_init(&packet, pkt_data, pkt_size);
    if (ret != MPP_OK) {
        fprintf(stderr, "[MppDecoder] mpp_packet_init failed ret=%d\n", ret);
        return 0;
    }
    mpp_packet_set_pts(packet, 0);
    if (pkt_eos) mpp_packet_set_eos(packet);

    do {
        RK_S32 times = 5;

        if (!pkt_done) {
            ret = mpi_->decode_put_packet(ctx_, packet);
            if (MPP_OK == ret) pkt_done = 1;
        }

        do {
            RK_S32 get_frm = 0;
            RK_U32 frm_eos = 0;

        try_again:
            ret = mpi_->decode_get_frame(ctx_, &frame);
            if (MPP_ERR_TIMEOUT == ret) {
                if (times > 0) {
                    times--;
                    usleep(2000);
                    goto try_again;
                }
            }
            if (MPP_OK != ret) break;

            if (frame) {
                if (mpp_frame_get_info_change(frame)) {
                    // 解码器需要重新配置 buffer group
                    // (简化处理：交给外部重新初始化)
                    RK_U32 buf_size = mpp_frame_get_buf_size(frame);
                    fprintf(stdout, "[MppDecoder] info change, buf_size=%u\n", buf_size);
                    mpi_->control(ctx_, MPP_DEC_SET_INFO_CHANGE_READY, nullptr);
                } else {
                    // 解码成功，通过回调输出帧
                    got_frames++;
                    if (callback_) {
                        MppFrameFormat format = mpp_frame_get_fmt(frame);
                        RK_U32 hor_stride = mpp_frame_get_hor_stride(frame);
                        RK_U32 ver_stride = mpp_frame_get_ver_stride(frame);
                        RK_U32 hor_width  = mpp_frame_get_width(frame);
                        RK_U32 ver_height = mpp_frame_get_height(frame);
                        void* data_vir = mpp_buffer_get_ptr(
                            mpp_frame_get_buffer(frame));

                        callback_(userdata_,
                                  static_cast<int>(hor_stride),
                                  static_cast<int>(ver_stride),
                                  static_cast<int>(hor_width),
                                  static_cast<int>(ver_height),
                                  static_cast<int>(format),
                                  -1,  // fd (not used for virt addr)
                                  data_vir, id_);
                    }
                }

                frm_eos = mpp_frame_get_eos(frame);
                mpp_frame_deinit(&frame);
                frame = nullptr;
                get_frm = 1;
            }

            if (pkt_eos && pkt_done && !frm_eos) {
                usleep(1000);
                continue;
            }
            if (frm_eos) break;
            if (get_frm) continue;
            break;
        } while (true);

        if (pkt_done) break;
        usleep(3000);
    } while (true);

    mpp_packet_deinit(&packet);
    return got_frames;
}

} // namespace lpd
