/**
 * @file rga_helper.h
 * @brief RGA 硬件加速封装 — 单例
 *
 * 对 librga (im2d.h) 的封装，提供 imresize / imcvtcolor / imblit。
 * 内部管理 DMA32 缓冲区，RGA 操作失败自动回退 OpenCV。
 *
 * 依赖: librga.so, dma_alloc (DMA_HEAP_DMA32_UNCACHED_PATH)
 */

#ifndef LOW_POWER_RGA_HELPER_H
#define LOW_POWER_RGA_HELPER_H

#include <opencv2/opencv.hpp>
#include <cstddef>
#include <cstdint>
#include "im2d.h"
#include "dma_alloc.h"

namespace lpd {

/// DMA32 缓冲区 RAII 封装 — 用于 RGA 零拷贝输入/输出
class RgaDma32Buffer {
public:
    RgaDma32Buffer() = default;
    ~RgaDma32Buffer() { release(); }

    RgaDma32Buffer(const RgaDma32Buffer&) = delete;
    RgaDma32Buffer& operator=(const RgaDma32Buffer&) = delete;

    /// 确保缓冲区至少 `bytes` 字节，必要时重新分配
    bool ensure(size_t bytes);

    void release();

    void*       data()       { return va_; }
    const void* data() const { return va_; }
    int         fd()   const { return fd_; }
    size_t      size() const { return size_; }
    rga_buffer_handle_t handle() const { return handle_; }

private:
    int   fd_     = -1;
    void* va_     = nullptr;
    size_t size_  = 0;
    rga_buffer_handle_t handle_ = 0;
};

/// RGA 硬件加速单例
class RgaHelper {
public:
    static RgaHelper& get();

    /// RGA 设备是否可用
    bool isAvailable() const { return available_; }

    /// RGA 缩放: src (任意尺寸 BGR) → dst (目标尺寸 BGR)
    /// @return true=RGA 成功, false=需 CPU fallback
    bool resize(const cv::Mat& src, cv::Mat& dst);

    /// RGA 颜色转换: src → dst (如 BGR↔RGB)
    /// @param conversion  cv::COLOR_* 风格: COLOR_BGR2RGB / COLOR_RGB2BGR
    bool cvtColor(const cv::Mat& src, cv::Mat& dst, int conversion);

    /// 预分配线程局部 DMA 缓冲区（源端 + 目标端）
    RgaDma32Buffer& srcBuffer(size_t bytes);
    RgaDma32Buffer& resizeBuffer(size_t bytes);
    RgaDma32Buffer& cvtBuffer(size_t bytes);

private:
    RgaHelper();
    ~RgaHelper() = default;
    RgaHelper(const RgaHelper&) = delete;
    RgaHelper& operator=(const RgaHelper&) = delete;

    bool available_ = false;
};

} // namespace lpd

#endif // LOW_POWER_RGA_HELPER_H
