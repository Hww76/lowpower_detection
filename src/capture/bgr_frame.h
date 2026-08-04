#ifndef LOW_POWER_BGR_FRAME_H
#define LOW_POWER_BGR_FRAME_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lpd {

struct BgrFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t bytes_per_pixel = 3;
    uint64_t sequence = 0;
    int64_t timestamp_us = 0;
    uint8_t* data = nullptr;
    size_t size = 0;
};

class BgrWorkspace {
public:
    int ensure(uint32_t width, uint32_t height);
    BgrFrame makeFrame(uint64_t sequence, int64_t timestamp_us);
    uint8_t* data() { return storage_.data(); }
    size_t size() const { return storage_.size(); }

private:
    std::vector<uint8_t> storage_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t stride_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_BGR_FRAME_H
