/**
 * @file mpp_encoder.h
 * @brief MPP 硬件编码器封装 — 从参考工程适配
 *
 * 用于推流模块，将 BGR/YUV 帧编码为 H264 数据。
 *
 * 参考: demo_multhread_decode_infer_mulmodel/include/mpp_encoder.h
 */

#ifndef LOW_POWER_MPP_ENCODER_H
#define LOW_POWER_MPP_ENCODER_H

#include <cstdint>
#include <rockchip/rk_mpi.h>

namespace lpd {

class MppEncoder {
public:
    MppEncoder();
    ~MppEncoder();

    /// 初始化编码器
    /// @param width   编码分辨率宽
    /// @param height  编码分辨率高
    /// @param fps     帧率
    /// @param bitrate 目标码率 (bps)
    /// @param codec   264=H.264, 265=H.265
    int init(int width, int height, int fps, int bitrate, int codec = 264);

    /// 编码一帧 BGR 图像 (内部用 RGA 做 BGR→YUV420P)
    /// @param bgr_data     BGR 图像数据
    /// @param width        图像宽度
    /// @param height       图像高度
    /// @param packet_data  输出: 编码后的 H264 数据
    /// @param packet_size  输出: 编码后数据大小
    /// @param bgr_stride   行步长 (0=width*3)
    int encodeFrame(uint8_t* bgr_data, int width, int height,
                    uint8_t* packet_data, int* packet_size, int bgr_stride = 0);

    /// 编码一帧 YUV420P 数据
    int encodeYuv(uint8_t* yuv_data, int yuv_size,
                  uint8_t* packet_data, int* packet_size);

    /// 获取 SPS/PPS 头信息 (用于 FFmpeg extradata)
    int getHeader(uint8_t* header_data, int* header_size);

    /// 释放资源
    void release();

    bool isInitialized() const { return initialized_; }

private:
    MppCtx      ctx_ = nullptr;
    MppApi*     mpi_ = nullptr;
    MppEncCfg   enc_cfg_ = nullptr;
    MppFrame    frame_ = nullptr;
    MppPacket   packet_ = nullptr;
    MppBufferGroup frm_grp_ = nullptr;
    MppBufferGroup pkt_grp_ = nullptr;

    int width_ = 0;
    int height_ = 0;
    int fps_ = 25;
    int bitrate_ = 2000000;
    MppCodingType codec_type_;
    bool initialized_ = false;

    // 预分配 YUV buffer
    uint8_t* yuv_buffer_ = nullptr;
    int yuv_buffer_size_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_MPP_ENCODER_H
