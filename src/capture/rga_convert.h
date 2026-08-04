#ifndef LOW_POWER_CAPTURE_RGA_CONVERT_H
#define LOW_POWER_CAPTURE_RGA_CONVERT_H

#include "capture/bgr_frame.h"
#include "capture/v4l2_capture.h"

namespace lpd {

int convertCapturedFrameToBgr(const CapturedFrame& frame, BgrFrame* output);
int applyBgrTransform(BgrFrame* frame, bool mirror, int rotation);

} // namespace lpd

#endif // LOW_POWER_CAPTURE_RGA_CONVERT_H
