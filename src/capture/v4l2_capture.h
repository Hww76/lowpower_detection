#ifndef LOW_POWER_V4L2_CAPTURE_H
#define LOW_POWER_V4L2_CAPTURE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lpd {

constexpr uint32_t kMaxVideoPlanes = 4;

struct V4L2CaptureConfig {
    std::string video_node;
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t pixel_format = 0;
    uint32_t buffer_count = 4;
    bool set_format = true;
};

struct CapturedPlane {
    const uint8_t* data = nullptr;
    size_t mapped_length = 0;
    uint32_t bytes_used = 0;
    uint32_t stride = 0;
    uint32_t data_offset = 0;
    int dmabuf_fd = -1;
};

struct CapturedFrame {
    uint32_t buffer_index = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t pixel_format = 0;
    uint32_t plane_count = 0;
    uint32_t sequence = 0;
    int64_t timestamp_us = 0;
    std::array<CapturedPlane, kMaxVideoPlanes> planes{};
};

class V4L2Capture {
public:
    V4L2Capture() = default;
    ~V4L2Capture();

    V4L2Capture(const V4L2Capture&) = delete;
    V4L2Capture& operator=(const V4L2Capture&) = delete;

    int open(const V4L2CaptureConfig& config);
    int start();
    int dequeue(CapturedFrame* frame, int timeout_ms);
    int requeue(uint32_t buffer_index);
    void stop();
    void close();

    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    uint32_t pixelFormat() const { return pixel_format_; }
    uint32_t planeCount() const { return plane_count_; }

private:
    struct MappedPlane {
        void* address = nullptr;
        size_t length = 0;
        int dmabuf_fd = -1;
    };
    struct MappedBuffer {
        std::array<MappedPlane, kMaxVideoPlanes> planes{};
    };

    int configure(const V4L2CaptureConfig& config);
    int requestAndMapBuffers(uint32_t count);
    int queueBuffer(uint32_t index);
    int ioctlRetry(unsigned long request, void* argument) const;
    bool isMplane() const;

    int fd_ = -1;
    bool streaming_ = false;
    uint32_t buf_type_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t pixel_format_ = 0;
    uint32_t plane_count_ = 0;
    std::array<uint32_t, kMaxVideoPlanes> strides_{};
    std::vector<MappedBuffer> buffers_;
};

} // namespace lpd

#endif // LOW_POWER_V4L2_CAPTURE_H
