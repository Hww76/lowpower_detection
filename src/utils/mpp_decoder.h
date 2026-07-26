/**
 * @file mpp_decoder.h
 * @brief MPP 硬件解码器封装 — 从参考工程适配
 *
 * 封装 Rockchip MPP API：
 *   - rk_mpi_init / rk_mpi_decode_put_packet / rk_mpi_decode_get_frame
 *
 * 参考: demo_multhread_decode_infer_mulmodel/include/mpp_decoder.h
 */

#ifndef LOW_POWER_MPP_DECODER_H
#define LOW_POWER_MPP_DECODER_H

#include <cstdint>
#include <functional>
#include <string>
#include <mutex>
#include <rockchip/rk_mpi.h>
#include <rockchip/mpp_frame.h>

namespace lpd {

/// MPP 解码帧回调: userdata, width_stride, height_stride, width, height, format, fd, data, id
using MppDecodeCallback = std::function<void(
    void* userdata, int width_stride, int height_stride,
    int width, int height, int format, int fd, void* data, int id)>;

class MppDecoder {
public:
    MppDecoder();
    ~MppDecoder();

    /// 初始化解码器
    /// @param codec_type  MPP_VIDEO_CodingAVC (H264) 或 MPP_VIDEO_CodingHEVC (H265)
    /// @param fps         帧率
    /// @param userdata    回调透传
    /// @param id          通道 ID
    int init(int codec_type, int fps, void* userdata, int id);

    /// 重置解码器
    int reset();

    /// 设置回调 (解码帧到达时调用)
    int setCallback(MppDecodeCallback callback);

    /// 送入一帧压缩数据
    /// @param pkt_data   H264/H265 编码数据
    /// @param pkt_size   数据长度
    /// @param pkt_eos    是否为结束包 (1=结束)
    int decode(uint8_t* pkt_data, int pkt_size, int pkt_eos);

private:
    MppCtx ctx_ = nullptr;
    MppApi* mpi_ = nullptr;
    MppParam param_ = nullptr;
    RK_U32 need_split_ = 1;
    RK_U32 width_ = 0;
    RK_U32 height_ = 0;
    MppCodingType codec_type_;
    MppDecodeCallback callback_;
    int fps_ = 25;
    void* userdata_ = nullptr;
    int id_ = 0;
    std::mutex mutex_;
};

} // namespace lpd

#endif // LOW_POWER_MPP_DECODER_H
