#include "capture/rga_convert.h"
#include "utils/logger.h"

#include <cstring>
#include <linux/videodev2.h>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include "im2d.h"

namespace lpd {
namespace {

bool validOutput(const BgrFrame* output) {
    if (!output || !output->data || output->bytes_per_pixel != 3 ||
        output->width == 0 || output->height == 0 || output->stride < output->width * 3) {
        return false;
    }
    return output->size >= static_cast<size_t>(output->stride) * output->height;
}

int softwareConvertToBgr(const CapturedFrame& frame, BgrFrame* output) {
    if (!validOutput(output) || frame.plane_count == 0 || !frame.planes[0].data) return -1;

    const uint8_t* data = frame.planes[0].data + frame.planes[0].data_offset;
    cv::Mat converted;
    if (frame.pixel_format == V4L2_PIX_FMT_NV12) {
        cv::Mat nv12(frame.height + frame.height / 2, frame.width, CV_8UC1,
                     const_cast<uint8_t*>(data), frame.planes[0].stride);
        cv::cvtColor(nv12, converted, cv::COLOR_YUV2BGR_NV12);
    } else if (frame.pixel_format == V4L2_PIX_FMT_YUYV) {
        cv::Mat yuyv(frame.height, frame.width, CV_8UC2,
                     const_cast<uint8_t*>(data), frame.planes[0].stride);
        cv::cvtColor(yuyv, converted, cv::COLOR_YUV2BGR_YUYV);
    } else if (frame.pixel_format == V4L2_PIX_FMT_BGR24) {
        cv::Mat bgr(frame.height, frame.width, CV_8UC3,
                    const_cast<uint8_t*>(data), frame.planes[0].stride);
        converted = bgr.clone();
    } else {
        return -1;
    }

    cv::Mat resized;
    cv::resize(converted, resized, cv::Size(output->width, output->height), 0, 0, cv::INTER_LINEAR);
    for (uint32_t y = 0; y < output->height; ++y) {
        std::memcpy(output->data + static_cast<size_t>(y) * output->stride,
                    resized.ptr(static_cast<int>(y)),
                    static_cast<size_t>(output->width) * 3);
    }
    return 0;
}

int convertToBgrRga(const CapturedFrame& frame, int src_format,
                    const uint8_t* src_data, uint32_t src_wstride,
                    uint32_t src_hstride, BgrFrame* output) {
    if (!validOutput(output) || !src_data || src_wstride == 0 || src_hstride == 0) return -1;

    rga_buffer_t src_img = wrapbuffer_virtualaddr_t(const_cast<uint8_t*>(src_data),
                                                    frame.width, frame.height,
                                                    src_wstride, src_hstride,
                                                    src_format);
    rga_buffer_t dst_img = wrapbuffer_virtualaddr_t(output->data,
                                                    output->width, output->height,
                                                    output->stride / 3, output->height,
                                                    RK_FORMAT_BGR_888);

    IM_STATUS status = imcheck(src_img, dst_img, {}, {});
    if (status != IM_STATUS_NOERROR && status != IM_STATUS_SUCCESS) {
        LOG_WARN("[RGA] V4L2 转 BGR 检查失败, 回退 OpenCV");
        return softwareConvertToBgr(frame, output);
    }

    status = improcess(src_img, dst_img, {}, {}, {}, {}, IM_SYNC);
    if (status != IM_STATUS_SUCCESS) {
        LOG_WARN("[RGA] V4L2 转 BGR 失败, 回退 OpenCV");
        return softwareConvertToBgr(frame, output);
    }
    return 0;
}

int softwareTransform(BgrFrame* frame, bool mirror, int rotation) {
    if (!validOutput(frame)) return -1;
    cv::Mat src(frame->height, frame->width, CV_8UC3, frame->data, frame->stride);
    cv::Mat transformed;
    if (mirror) cv::flip(src, transformed, 0);
    else transformed = src.clone();

    switch (rotation) {
        case 0: break;
        case 90: cv::rotate(transformed, transformed, cv::ROTATE_90_CLOCKWISE); break;
        case 180: cv::rotate(transformed, transformed, cv::ROTATE_180); break;
        case 270: cv::rotate(transformed, transformed, cv::ROTATE_90_COUNTERCLOCKWISE); break;
        default: return -1;
    }

    cv::Mat resized;
    cv::resize(transformed, resized, cv::Size(frame->width, frame->height), 0, 0, cv::INTER_LINEAR);
    for (uint32_t y = 0; y < frame->height; ++y) {
        std::memcpy(frame->data + static_cast<size_t>(y) * frame->stride,
                    resized.ptr(static_cast<int>(y)),
                    static_cast<size_t>(frame->width) * 3);
    }
    return 0;
}

} // namespace

int convertCapturedFrameToBgr(const CapturedFrame& frame, BgrFrame* output) {
    if (!validOutput(output) || frame.plane_count == 0 || !frame.planes[0].data) return -1;

    const uint8_t* src = frame.planes[0].data + frame.planes[0].data_offset;
    if (frame.pixel_format == V4L2_PIX_FMT_BGR24) {
        uint32_t stride = frame.planes[0].stride ? frame.planes[0].stride / 3 : frame.width;
        return convertToBgrRga(frame, RK_FORMAT_BGR_888, src, stride, frame.height, output);
    }
    if (frame.pixel_format == V4L2_PIX_FMT_NV12) {
        uint32_t stride = frame.planes[0].stride ? frame.planes[0].stride : frame.width;
        return convertToBgrRga(frame, RK_FORMAT_YCbCr_420_SP, src, stride, frame.height, output);
    }
    if (frame.pixel_format == V4L2_PIX_FMT_YUYV) {
        uint32_t stride = frame.planes[0].stride ? frame.planes[0].stride / 2 : frame.width;
        return convertToBgrRga(frame, RK_FORMAT_YUYV_422, src, stride, frame.height, output);
    }

    LOG_ERROR("[V4L2] 不支持的采集格式 %#x", frame.pixel_format);
    return -1;
}

int applyBgrTransform(BgrFrame* frame, bool mirror, int rotation) {
    if (!validOutput(frame)) return -1;
    if (!mirror && rotation == 0) return 0;

    int usage = IM_SYNC;
    if (mirror) usage |= IM_HAL_TRANSFORM_FLIP_V;
    switch (rotation) {
        case 0: break;
        case 90: usage |= IM_HAL_TRANSFORM_ROT_90; break;
        case 180: usage |= IM_HAL_TRANSFORM_ROT_180; break;
        case 270: usage |= IM_HAL_TRANSFORM_ROT_270; break;
        default:
            LOG_ERROR("[RGA] 不支持的旋转角度 %d", rotation);
            return -1;
    }

    std::vector<uint8_t> scratch(frame->size, 0);
    rga_buffer_t src = wrapbuffer_virtualaddr_t(frame->data, frame->width, frame->height,
                                                frame->stride / 3, frame->height, RK_FORMAT_BGR_888);
    rga_buffer_t dst = wrapbuffer_virtualaddr_t(scratch.data(), frame->width, frame->height,
                                                frame->stride / 3, frame->height, RK_FORMAT_BGR_888);

    IM_STATUS status = imcheck(src, dst, {}, {});
    if (status != IM_STATUS_NOERROR && status != IM_STATUS_SUCCESS) {
        LOG_WARN("[RGA] BGR 变换检查失败, 回退 OpenCV");
        return softwareTransform(frame, mirror, rotation);
    }

    status = improcess(src, dst, {}, {}, {}, {}, usage);
    if (status != IM_STATUS_SUCCESS) {
        LOG_WARN("[RGA] BGR 变换失败, 回退 OpenCV");
        return softwareTransform(frame, mirror, rotation);
    }

    std::memcpy(frame->data, scratch.data(), frame->size);
    return 0;
}

} // namespace lpd
