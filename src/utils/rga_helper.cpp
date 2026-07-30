/**
 * @file rga_helper.cpp
 * @brief RGA 硬件加速封装实现
 *
 * RGA 操作优先，失败自动回退 OpenCV。
 * 源端和目标端均使用 DMA32 缓冲区，走 DMA→DMA 路径，
 * 避免堆内存 virtualaddr 导入导致的 IOMMU 映射泄漏。
 */

#include "rga_helper.h"
#include <cstring>
#include <cstdio>

namespace lpd {

static int align16(int v) {
    return (v + 15) & ~15;
}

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

    const int channels = src.channels();
    if (channels != 3 || dst.channels() != 3) return false;

    // RK RGA 对 BGR888 的 width stride 要求 16 对齐。
    // 例如 300x300 的 BGR 图，wstride 不能填 300，要填 304。
    const int src_wstride = align16(src.cols);
    const int dst_wstride = align16(dst.cols);
    const size_t src_bytes = static_cast<size_t>(src_wstride) * src.rows * channels;
    const size_t dst_bytes = static_cast<size_t>(dst_wstride) * dst.rows * channels;

    // 源和目标都用 DMA32 缓冲区，走 DMA→DMA 路径
    // 避免 wrapbuffer_virtualaddr 对堆内存创建 IOMMU 映射导致的句柄泄漏
    if (!srcBuffer(src_bytes).ensure(src_bytes)) return false;
    if (!resizeBuffer(dst_bytes).ensure(dst_bytes)) return false;

    // CPU 拷贝 源 → DMA（一次性，后续 RGA 操作仅在 DMA 缓冲区之间）
    auto& src_dma = srcBuffer(src_bytes);
    auto& dst_dma = resizeBuffer(dst_bytes);
    copyMatToDmaPadded(src, src_dma.data(), src_wstride, channels);
    dma_sync_cpu_to_device(src_dma.fd());

    // 用 handle/fd 包装 DMA buffer。不要用 wrapbuffer_virtualaddr 包装 DMA 的 mmap 地址，
    // 否则 librga 仍可能按普通虚拟地址导入，imresize 在 RK3588 上容易返回 -1。
    rga_buffer_t src_buf = wrapbuffer_handle_t(
        src_dma.handle(),
        src.cols, src.rows, src_wstride, src.rows,
        RK_FORMAT_BGR_888);
    rga_buffer_t dst_buf = wrapbuffer_handle_t(
        dst_dma.handle(),
        dst.cols, dst.rows, dst_wstride, dst.rows,
        RK_FORMAT_BGR_888);

    IM_STATUS check = imcheck(src_buf, dst_buf, {}, {});
    if (check != IM_STATUS_NOERROR && check != IM_STATUS_SUCCESS) {
        static int check_log_count = 0;
        if (check_log_count++ < 3)
            fprintf(stderr, "[RGA] imresize check failed (%d): %s\n", (int)check, imStrError_t(check));
        return false;
    }

    IM_STATUS st = imresize(src_buf, dst_buf);
    if (st != IM_STATUS_SUCCESS) {
        static int log_count = 0;
        if (log_count++ < 3)
            fprintf(stderr, "[RGA] imresize failed (%d)\n", (int)st);
        return false;
    }

    // DMA → dst Mat
    dma_sync_device_to_cpu(dst_dma.fd());
    copyDmaPaddedToMat(dst_dma.data(), dst, dst_wstride, channels);
    return true;
}

bool RgaHelper::cvtColor(const cv::Mat& src, cv::Mat& dst, int conversion) {
    if (!available_ || src.empty()) return false;

    const int src_channels = src.channels();
    const int dst_channels = dst.channels();
    if (src_channels != 3 || dst_channels != 3) return false;

    const int src_wstride = align16(src.cols);
    const int dst_wstride = align16(dst.cols);
    const size_t src_bytes = static_cast<size_t>(src_wstride) * src.rows * src_channels;
    const size_t dst_bytes = static_cast<size_t>(dst_wstride) * dst.rows * dst_channels;

    // 源和目标都用 DMA32 缓冲区，走 DMA→DMA 路径
    if (!srcBuffer(src_bytes).ensure(src_bytes)) return false;
    if (!cvtBuffer(dst_bytes).ensure(dst_bytes)) return false;

    // CPU 拷贝 源 → DMA
    auto& src_dma = srcBuffer(src_bytes);
    auto& dst_dma = cvtBuffer(dst_bytes);
    copyMatToDmaPadded(src, src_dma.data(), src_wstride, src_channels);
    dma_sync_cpu_to_device(src_dma.fd());

    // 确定 RGA 目标格式
    int dst_format;
    switch (conversion) {
        case cv::COLOR_BGR2RGB:
            dst_format = RK_FORMAT_RGB_888;
            break;
        default:
            return false;  // 不支持的转换
    }

    rga_buffer_t src_buf = wrapbuffer_handle_t(
        src_dma.handle(),
        src.cols, src.rows, src_wstride, src.rows,
        RK_FORMAT_BGR_888);
    rga_buffer_t dst_buf = wrapbuffer_handle_t(
        dst_dma.handle(),
        dst.cols, dst.rows, dst_wstride, dst.rows,
        dst_format);

    IM_STATUS check = imcheck(src_buf, dst_buf, {}, {}, IM_COLOR_SPACE_DEFAULT);
    if (check != IM_STATUS_NOERROR && check != IM_STATUS_SUCCESS) {
        static int check_log_count = 0;
        if (check_log_count++ < 3)
            fprintf(stderr, "[RGA] imcvtcolor check failed (%d): %s\n", (int)check, imStrError_t(check));
        return false;
    }

    IM_STATUS st = imcvtcolor(src_buf, dst_buf,
                               RK_FORMAT_BGR_888, dst_format,
                               IM_COLOR_SPACE_DEFAULT);
    if (st != IM_STATUS_SUCCESS) {
        static int log_count = 0;
        if (log_count++ < 3)
            fprintf(stderr, "[RGA] imcvtcolor failed (%d)\n", (int)st);
        return false;
    }

    dma_sync_device_to_cpu(dst_dma.fd());
    copyDmaPaddedToMat(dst_dma.data(), dst, dst_wstride, dst_channels);
    return true;
}

RgaDma32Buffer& RgaHelper::srcBuffer(size_t bytes) {
    static thread_local RgaDma32Buffer buf;
    buf.ensure(bytes);
    return buf;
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
