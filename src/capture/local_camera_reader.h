#ifndef LOW_POWER_LOCAL_CAMERA_READER_H
#define LOW_POWER_LOCAL_CAMERA_READER_H

#include "capture/bgr_frame.h"
#include "capture/v4l2_capture.h"
#include "config/app_config.h"
#include "utils/frame_buffer.h"
#include "utils/types.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace lpd {

class LocalCameraReader {
public:
    LocalCameraReader(int channel_id, const AppConfig::CameraConfig& cam_config,
                      FrameBuffer<ChannelFrame>* output_buffer);
    ~LocalCameraReader();

    LocalCameraReader(const LocalCameraReader&) = delete;
    LocalCameraReader& operator=(const LocalCameraReader&) = delete;

    bool open();
    void start();
    void stop();

    bool isRunning() const { return running_.load(); }
    int getWidth() const { return width_; }
    int getHeight() const { return height_; }
    double getFps() const { return fps_; }

private:
    bool openNode(const std::string& node);
    void runLoop();
    uint32_t pixelFormat() const;

    int channel_id_ = 0;
    AppConfig::CameraConfig cam_config_;
    FrameBuffer<ChannelFrame>* output_buffer_ = nullptr;

    V4L2Capture capture_;
    BgrWorkspace workspace_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
    std::thread thread_;

    int width_ = 0;
    int height_ = 0;
    double fps_ = 25.0;
    int64_t frame_index_ = 0;
};

} // namespace lpd

#endif // LOW_POWER_LOCAL_CAMERA_READER_H
