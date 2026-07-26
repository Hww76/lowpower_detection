/**
 * @file rga_helper.cpp
 * @brief RGA 硬件加速封装实现
 *
 * RGA 操作优先，失败自动回退 OpenCV。
 * DMA32 缓冲区用于 RGA 目标端，免 CPU 拷贝后再复制开销。
 */

#include "rga_helper.h"
#include <cstring>
#include <cstdio>

namespace lpd {

// ================================================================
// RgaDma32Buffer
// ================================================================

bool RgaDma32Buffer::ensure(size_t bytes) {
    if (bytes == 0) return false;
    if (va_ && size_ >= bytes && handle_ > 0) return true;

    release();

    int ret = dma_buf_alloc(DMA_HEAP_DMA32_UNCACHED_PATH, bytes, &fd_, &va_);
    if (ret < 0 || fd_ < 0 || va_ == nullptr) {
        fd_ = -1;
        va_ = nullptr;
        size_ = 0;
        static int log_count = 0;
        if (log_count++ < 3)
            fprintf(stderr, "[RGA] dma_buf_alloc(%zu) failed, ret=%d\n", bytes, ret);
        return false;
    }

    handle_ = importbuffer_fd(fd_, static_cast<int>(bytes));
    if (handle_ == 0) {
        dma_buf_free(bytes, &fd_, va_);
        va_ = nullptr;
        size_ = 0;
        return false;
    }

    size_ = bytes;
    return true;
}

void RgaDma32Buffer::release() {
    if (handle_ > 0) {
        releasebuffer_handle(handle_);
        handle_ = 0;
    }
    if (va_ != nullptr && fd_ >= 0) {
        dma_buf_free(size_, &fd_, va_);
    }
    va_ = nullptr;
    fd_ = -1;
    size_ = 0;
}

// ================================================================
// RgaHelper
// ================================================================

RgaHelper& RgaHelper::get() {
    static RgaHelper instance;
    return instance;
}

RgaHelper::RgaHelper() {
    // 探测 RGA 设备可用性：尝试打开 /dev/rga 或调用 imresize 空操作
    // 简单方式：检查 DMA heap 节点是否存在（RGA 依赖 DMA 缓冲区）
    int test_fd = -1;
    void* test_va = nullptr;
    int ret = dma_buf_alloc(DMA_HEAP_DMA32_UNCACHED_PATH, 4096, &test_fd, &test_va);
    if (ret == 0 && test_fd >= 0 && test_va) {
        // 进一步验证 rga import 是否工作
        rga_buffer_handle_t h = importbuffer_fd(test_fd, 4096);
        if (h > 0) {
            available_ = true;
            releasebuffer_handle(h);
        }
        dma_buf_free(4096, &test_fd, test_va);
    }

    if (available_)
        fprintf(stdout, "[RgaHelper] RGA hardware available\n");
    else
        fprintf(stdout, "[RgaHelper] RGA unavailable, will use OpenCV fallback\n");
}

bool RgaHelper::resize(const cv::Mat& src, cv::Mat& dst) {
    if (!available_ || src.empty()) return false;

    const size_t bytes = static_cast<size_t>(dst.cols) * dst.rows * dst.channels();
    if (!resizeBuffer(bytes).ensure(bytes))
        return false;

    rga_buffer_t src_buf = wrapbuffer_virtualaddr(
        const_cast<void*>(static_cast<const void*>(src.data)),
        src.cols, src.rows, RK_FORMAT_BGR_888);
    rga_buffer_t dst_buf = wrapbuffer_virtualaddr(
        resizeBuffer(bytes).data(),
        dst.cols, dst.rows, RK_FORMAT_BGR_888);

    IM_STATUS st = imresize(src_buf, dst_buf);
    if (st != IM_STATUS_SUCCESS) {
        static int log_count = 0;
        if (log_count++ < 3)
            fprintf(stderr, "[RGA] imresize failed (%d)\n", (int)st);
        return false;
    }

    // DMA → dst Mat
    dma_sync_device_to_cpu(resizeBuffer(bytes).fd());
    std::memcpy(dst.data, resizeBuffer(bytes).data(), bytes);
    return true;
}

bool RgaHelper::cvtColor(const cv::Mat& src, cv::Mat& dst, int conversion) {
    if (!available_ || src.empty()) return false;

    const size_t bytes = static_cast<size_t>(dst.cols) * dst.rows * dst.channels();
    if (!cvtBuffer(bytes).ensure(bytes))
        return false;

    // 确定 RGA 格式
    rga_buffer_t src_buf = wrapbuffer_virtualaddr(
        const_cast<void*>(static_cast<const void*>(src.data)),
        src.cols, src.rows, RK_FORMAT_BGR_888);

    rga_format_t dst_format;
    switch (conversion) {
        case cv::COLOR_BGR2RGB:
            dst_format = RK_FORMAT_RGB_888;
            break;
        case cv::COLOR_RGB2BGR:
            dst_format = RK_FORMAT_BGR_888;
            break;
        default:
            return false;  // 不支持的转换
    }

    rga_buffer_t dst_buf = wrapbuffer_virtualaddr(
        cvtBuffer(bytes).data(),
        dst.cols, dst.rows, dst_format);

    IM_STATUS st = imcvtcolor(src_buf, dst_buf,
                               RK_FORMAT_BGR_888, dst_format,
                               IM_COLOR_SPACE_DEFAULT);
    if (st != IM_STATUS_SUCCESS) {
        static int log_count = 0;
        if (log_count++ < 3)
            fprintf(stderr, "[RGA] imcvtcolor failed (%d)\n", (int)st);
        return false;
    }

    dma_sync_device_to_cpu(cvtBuffer(bytes).fd());
    std::memcpy(dst.data, cvtBuffer(bytes).data(), bytes);
    return true;
}

RgaDma32Buffer& RgaHelper::resizeBuffer(size_t bytes) {
    static thread_local RgaDma32Buffer buf;
    buf.ensure(bytes);
    return buf;
}

RgaDma32Buffer& RgaHelper::cvtBuffer(size_t bytes) {
    static thread_local RgaDma32Buffer buf;
    buf.ensure(bytes);
    return buf;
}

} // namespace lpd
