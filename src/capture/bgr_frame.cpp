#include "capture/bgr_frame.h"

namespace lpd {

int BgrWorkspace::ensure(uint32_t width, uint32_t height) {
    const uint32_t stride = width * 3;
    const size_t size = static_cast<size_t>(stride) * height;
    if (width_ == width && height_ == height && stride_ == stride && storage_.size() == size) {
        return 0;
    }
    storage_.assign(size, 0);
    width_ = width;
    height_ = height;
    stride_ = stride;
    return 0;
}

BgrFrame BgrWorkspace::makeFrame(uint64_t sequence, int64_t timestamp_us) {
    BgrFrame frame;
    frame.width = width_;
    frame.height = height_;
    frame.stride = stride_;
    frame.bytes_per_pixel = 3;
    frame.sequence = sequence;
    frame.timestamp_us = timestamp_us;
    frame.data = storage_.data();
    frame.size = storage_.size();
    return frame;
}

} // namespace lpd
