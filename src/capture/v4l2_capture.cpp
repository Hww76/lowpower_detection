#include "capture/v4l2_capture.h"
#include "utils/logger.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace lpd {
namespace {

void fourccToString(uint32_t fourcc, char text[5]) {
    text[0] = static_cast<char>(fourcc & 0xff);
    text[1] = static_cast<char>((fourcc >> 8) & 0xff);
    text[2] = static_cast<char>((fourcc >> 16) & 0xff);
    text[3] = static_cast<char>((fourcc >> 24) & 0xff);
    text[4] = '\0';
}

} // namespace

V4L2Capture::~V4L2Capture() {
    close();
}

int V4L2Capture::ioctlRetry(unsigned long request, void* argument) const {
    int result;
    do {
        result = ioctl(fd_, request, argument);
    } while (result < 0 && errno == EINTR);
    return result;
}

bool V4L2Capture::isMplane() const {
    return buf_type_ == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
}

int V4L2Capture::open(const V4L2CaptureConfig& config) {
    close();

    fd_ = ::open(config.video_node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
        LOG_ERROR("[V4L2] 打开 %s 失败: %s", config.video_node.c_str(), std::strerror(errno));
        return -1;
    }

    v4l2_capability capability{};
    if (ioctlRetry(VIDIOC_QUERYCAP, &capability) < 0) {
        LOG_ERROR("[V4L2] VIDIOC_QUERYCAP 失败: %s", std::strerror(errno));
        close();
        return -1;
    }

    const uint32_t caps = capability.device_caps ? capability.device_caps : capability.capabilities;
    if (caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) {
        buf_type_ = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    } else if (caps & V4L2_CAP_VIDEO_CAPTURE) {
        buf_type_ = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    } else {
        LOG_ERROR("[V4L2] 节点未提供采集能力 caps=%#x", caps);
        close();
        return -1;
    }

    if (!(caps & V4L2_CAP_STREAMING)) {
        LOG_ERROR("[V4L2] 节点缺少 streaming 能力 caps=%#x", caps);
        close();
        return -1;
    }

    LOG_INFO("[V4L2] 驱动=%s 设备=%s 总线=%s caps=%#x",
             capability.driver, capability.card, capability.bus_info, caps);

    if (configure(config) != 0 || requestAndMapBuffers(config.buffer_count) != 0) {
        close();
        return -1;
    }
    return 0;
}

int V4L2Capture::configure(const V4L2CaptureConfig& config) {
    v4l2_format format{};
    format.type = buf_type_;

    if (ioctlRetry(VIDIOC_G_FMT, &format) < 0) {
        LOG_ERROR("[V4L2] VIDIOC_G_FMT 失败: %s", std::strerror(errno));
        return -1;
    }

    if (config.set_format) {
        if (isMplane()) {
            format.fmt.pix_mp.width = config.width;
            format.fmt.pix_mp.height = config.height;
            format.fmt.pix_mp.pixelformat = config.pixel_format;
            format.fmt.pix_mp.field = V4L2_FIELD_NONE;
        } else {
            format.fmt.pix.width = config.width;
            format.fmt.pix.height = config.height;
            format.fmt.pix.pixelformat = config.pixel_format;
            format.fmt.pix.field = V4L2_FIELD_NONE;
        }
        if (ioctlRetry(VIDIOC_S_FMT, &format) < 0) {
            LOG_ERROR("[V4L2] VIDIOC_S_FMT 失败: %s", std::strerror(errno));
            return -1;
        }
    }

    if (isMplane()) {
        width_ = format.fmt.pix_mp.width;
        height_ = format.fmt.pix_mp.height;
        pixel_format_ = format.fmt.pix_mp.pixelformat;
        plane_count_ = format.fmt.pix_mp.num_planes;
        if (plane_count_ == 0 || plane_count_ > kMaxVideoPlanes) {
            LOG_ERROR("[V4L2] 不支持的 plane 数量 %u", plane_count_);
            return -1;
        }
        for (uint32_t i = 0; i < plane_count_; ++i) {
            strides_[i] = format.fmt.pix_mp.plane_fmt[i].bytesperline;
        }
    } else {
        width_ = format.fmt.pix.width;
        height_ = format.fmt.pix.height;
        pixel_format_ = format.fmt.pix.pixelformat;
        plane_count_ = 1;
        strides_[0] = format.fmt.pix.bytesperline;
    }

    char fourcc[5];
    fourccToString(pixel_format_, fourcc);
    LOG_INFO("[V4L2] 协商结果=%ux%u 格式=%s planes=%u 类型=%s",
             width_, height_, fourcc, plane_count_,
             isMplane() ? "VIDEO_CAPTURE_MPLANE" : "VIDEO_CAPTURE");
    return 0;
}

int V4L2Capture::requestAndMapBuffers(uint32_t count) {
    v4l2_requestbuffers request{};
    request.count = count;
    request.type = buf_type_;
    request.memory = V4L2_MEMORY_MMAP;

    if (ioctlRetry(VIDIOC_REQBUFS, &request) < 0) {
        LOG_ERROR("[V4L2] VIDIOC_REQBUFS 失败: %s", std::strerror(errno));
        return -1;
    }
    if (request.count < 2) {
        LOG_ERROR("[V4L2] 驱动仅返回 %u 个缓冲区", request.count);
        return -1;
    }

    buffers_.resize(request.count);
    for (uint32_t index = 0; index < request.count; ++index) {
        v4l2_buffer buffer{};
        std::array<v4l2_plane, kMaxVideoPlanes> planes{};
        buffer.type = buf_type_;
        buffer.memory = V4L2_MEMORY_MMAP;
        buffer.index = index;
        if (isMplane()) {
            buffer.length = plane_count_;
            buffer.m.planes = planes.data();
        }

        if (ioctlRetry(VIDIOC_QUERYBUF, &buffer) < 0) {
            LOG_ERROR("[V4L2] VIDIOC_QUERYBUF[%u] 失败: %s", index, std::strerror(errno));
            return -1;
        }

        if (isMplane()) {
            for (uint32_t p = 0; p < plane_count_; ++p) {
                if (planes[p].length == 0) return -1;
                void* address = mmap(nullptr, planes[p].length, PROT_READ | PROT_WRITE,
                                     MAP_SHARED, fd_, planes[p].m.mem_offset);
                if (address == MAP_FAILED) {
                    LOG_ERROR("[V4L2] mmap buffer=%u plane=%u 失败: %s", index, p, std::strerror(errno));
                    return -1;
                }
                buffers_[index].planes[p].address = address;
                buffers_[index].planes[p].length = planes[p].length;

                v4l2_exportbuffer export_buffer{};
                export_buffer.type = buf_type_;
                export_buffer.index = index;
                export_buffer.plane = p;
                export_buffer.flags = O_CLOEXEC;
                if (ioctlRetry(VIDIOC_EXPBUF, &export_buffer) == 0) {
                    buffers_[index].planes[p].dmabuf_fd = export_buffer.fd;
                }
            }
        } else {
            if (buffer.length == 0) return -1;
            void* address = mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE,
                                 MAP_SHARED, fd_, buffer.m.offset);
            if (address == MAP_FAILED) {
                LOG_ERROR("[V4L2] mmap buffer=%u 失败: %s", index, std::strerror(errno));
                return -1;
            }
            buffers_[index].planes[0].address = address;
            buffers_[index].planes[0].length = buffer.length;

            v4l2_exportbuffer export_buffer{};
            export_buffer.type = buf_type_;
            export_buffer.index = index;
            export_buffer.plane = 0;
            export_buffer.flags = O_CLOEXEC;
            if (ioctlRetry(VIDIOC_EXPBUF, &export_buffer) == 0) {
                buffers_[index].planes[0].dmabuf_fd = export_buffer.fd;
            }
        }

        if (queueBuffer(index) != 0) return -1;
    }

    LOG_INFO("[V4L2] 已映射并入队 %zu 个缓冲区", buffers_.size());
    return 0;
}

int V4L2Capture::queueBuffer(uint32_t index) {
    v4l2_buffer buffer{};
    std::array<v4l2_plane, kMaxVideoPlanes> planes{};
    buffer.type = buf_type_;
    buffer.memory = V4L2_MEMORY_MMAP;
    buffer.index = index;
    if (isMplane()) {
        buffer.length = plane_count_;
        buffer.m.planes = planes.data();
    }
    if (ioctlRetry(VIDIOC_QBUF, &buffer) < 0) {
        LOG_ERROR("[V4L2] VIDIOC_QBUF[%u] 失败: %s", index, std::strerror(errno));
        return -1;
    }
    return 0;
}

int V4L2Capture::start() {
    if (fd_ < 0 || buffers_.empty()) return -1;
    v4l2_buf_type type = static_cast<v4l2_buf_type>(buf_type_);
    if (ioctlRetry(VIDIOC_STREAMON, &type) < 0) {
        LOG_ERROR("[V4L2] VIDIOC_STREAMON 失败: %s", std::strerror(errno));
        return -1;
    }
    streaming_ = true;
    LOG_INFO("[V4L2] 流式采集已启动");
    return 0;
}

int V4L2Capture::dequeue(CapturedFrame* frame, int timeout_ms) {
    if (!frame || !streaming_) return -1;

    pollfd descriptor{fd_, POLLIN | POLLPRI, 0};
    int poll_result;
    do {
        poll_result = poll(&descriptor, 1, timeout_ms);
    } while (poll_result < 0 && errno == EINTR);

    if (poll_result == 0) return 1;
    if (poll_result < 0) {
        LOG_ERROR("[V4L2] poll 失败: %s", std::strerror(errno));
        return -1;
    }

    v4l2_buffer buffer{};
    std::array<v4l2_plane, kMaxVideoPlanes> planes{};
    buffer.type = buf_type_;
    buffer.memory = V4L2_MEMORY_MMAP;
    if (isMplane()) {
        buffer.length = plane_count_;
        buffer.m.planes = planes.data();
    }

    if (ioctlRetry(VIDIOC_DQBUF, &buffer) < 0) {
        if (errno == EAGAIN) return 1;
        LOG_ERROR("[V4L2] VIDIOC_DQBUF 失败: %s", std::strerror(errno));
        return -1;
    }
    if (buffer.index >= buffers_.size()) {
        LOG_ERROR("[V4L2] 驱动返回无效 buffer index %u", buffer.index);
        return -1;
    }

    *frame = {};
    frame->buffer_index = buffer.index;
    frame->width = width_;
    frame->height = height_;
    frame->pixel_format = pixel_format_;
    frame->plane_count = plane_count_;
    frame->sequence = buffer.sequence;
    frame->timestamp_us = static_cast<int64_t>(buffer.timestamp.tv_sec) * 1000000LL +
                          buffer.timestamp.tv_usec;

    if (isMplane()) {
        for (uint32_t p = 0; p < plane_count_; ++p) {
            frame->planes[p].data = static_cast<const uint8_t*>(buffers_[buffer.index].planes[p].address);
            frame->planes[p].mapped_length = buffers_[buffer.index].planes[p].length;
            frame->planes[p].bytes_used = planes[p].bytesused;
            frame->planes[p].stride = strides_[p];
            frame->planes[p].data_offset = planes[p].data_offset;
            frame->planes[p].dmabuf_fd = buffers_[buffer.index].planes[p].dmabuf_fd;
        }
    } else {
        frame->planes[0].data = static_cast<const uint8_t*>(buffers_[buffer.index].planes[0].address);
        frame->planes[0].mapped_length = buffers_[buffer.index].planes[0].length;
        frame->planes[0].bytes_used = buffer.bytesused;
        frame->planes[0].stride = strides_[0];
        frame->planes[0].data_offset = 0;
        frame->planes[0].dmabuf_fd = buffers_[buffer.index].planes[0].dmabuf_fd;
    }
    return 0;
}

int V4L2Capture::requeue(uint32_t buffer_index) {
    if (buffer_index >= buffers_.size()) return -1;
    return queueBuffer(buffer_index);
}

void V4L2Capture::stop() {
    if (!streaming_) return;
    if (fd_ < 0) {
        streaming_ = false;
        return;
    }
    v4l2_buf_type type = static_cast<v4l2_buf_type>(buf_type_);
    if (ioctlRetry(VIDIOC_STREAMOFF, &type) < 0) {
        LOG_WARN("[V4L2] VIDIOC_STREAMOFF 失败: %s", std::strerror(errno));
    }
    streaming_ = false;
}

void V4L2Capture::close() {
    stop();
    for (auto& buffer : buffers_) {
        for (uint32_t p = 0; p < kMaxVideoPlanes; ++p) {
            if (buffer.planes[p].dmabuf_fd >= 0) {
                ::close(buffer.planes[p].dmabuf_fd);
                buffer.planes[p].dmabuf_fd = -1;
            }
            if (buffer.planes[p].address) {
                munmap(buffer.planes[p].address, buffer.planes[p].length);
                buffer.planes[p] = {};
            }
        }
    }
    buffers_.clear();
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

} // namespace lpd
