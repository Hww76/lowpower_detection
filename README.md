# Low Power Detection

[![Platform](https://img.shields.io/badge/platform-RK3588-orange)](https://www.rock-chips.com/)
[![Language](https://img.shields.io/badge/language-C%2B%2B17-blue)](https://en.cppreference.com/w/cpp/17)
[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)

> **English** | [中文](#low-power-detection-1)

A smart surveillance system that runs in low‑FPS standby mode and automatically switches to high‑FPS recording when a person approaches **or vehicle shaking is detected** (via gyroscope). Features 4‑channel **2×2 composite recording** with full hardware acceleration (MPP + RGA + 3‑core NPU).

---

## Table of Contents

- [Overview](#overview)
- [Features](#features)
- [Architecture](#architecture)
- [Data Flow](#data-flow)
- [Project Structure](#project-structure)
- [Quick Start](#quick-start)
- [Configuration](#configuration)
- [Build from Source](#build-from-source)
- [Testing](#testing)
- [Roadmap](#roadmap)
- [License](#license)

---

## Overview

**Low Power Detection** is a C++ smart surveillance pipeline designed for the **Rockchip RK3588** embedded platform. It supports 4‑channel video capture (RTSP cameras, MIPI/USB V4L2, or local MP4 files), **3‑core NPU parallel person detection**, and automatic alert recording — with a focus on low power consumption and modular architecture.

### State Machine

```
  ┌──────────┐  person close OR shaking   ┌──────────┐
  │  WATCH   │ ────────────────────────▶   │  ALERT   │
  │ 值守     │                             │ 报警     │
  │ skip=10* │   ◀─────────────────────── │ skip=5*  │
  │ ~3 fps   │  no person + no shake      │ ~25 fps  │
  └──────────┘  for hold_time ms           └──────────┘
       * configurable via                        │
     watch_frame_skip                 ┌──────────┴───────────┐
                                      │  RGA 2x2 compose       │
                                      │  4×640x640 → 1280x1080 │
                                      │  (every frame)          │
                                      └───────────┬───────────┘
                                                  │
                                      ┌───────────┴───────────┐
                                      │  MPP H.264 encode      │
                                      │  + FFmpeg MP4 mux      │
                                      └───────────┬───────────┘
                                                  │
                                      ┌───────────┴───────────┐
                                      │  RTMP push (post-alert)│
                                      └───────────────────────┘
            * configurable via alert_frame_skip
```

- **WATCH** — Low‑FPS standby: skips frames, runs NPU inference every `watch_frame_skip` frames (~3 fps inference when skip=10), minimizes NPU/power usage. Skipped frames are discarded (no callback).
- **ALERT** — Full‑FPS recording: **every frame** triggers 2×2 compose + MPP encode + MP4 recording. NPU inference may be skipped per `alert_frame_skip` (e.g., infer every 5th frame), reusing cached detections for skipped frames.
- **Transition** — Global state: **any channel detects a close person OR gyroscope detects shaking** → ALERT. All channels clear + no shaking for `alert_hold_time_ms` → WATCH.

### Alert Trigger Sources

| Trigger | Source | Detection Method |
|---------|--------|-----------------|
| Person proximity | NPU inference (per channel) | BBox area ratio > `proximity_area_ratio` |
| Vehicle shaking | SH3001/L3G4200D gyroscope | 3‑axis angular velocity magnitude > threshold |

Both sources feed into the same state machine — if **either** fires, ALERT is entered and maintained until **both** are clear for `alert_hold_time_ms`.

---

## Features

| Feature | Description |
|---------|-------------|
| **Multi‑channel** | Up to 4 independent camera inputs (RTSP/MIPI/USB/MP4) |
| **3‑core NPU parallel** | 3 RknnDetector instances bound to NPU Core 0/1/2, ThreadPool parallel dispatch |
| **Hardware codec** | MPP hardware decode (H.264/H.265) + encode |
| **RGA image processing** | Hardware resize, color conversion, 2×2 composition (CPU fallback) |
| **2×2 composite recording** | 4 channels merged into single 1280×1080 MP4 |
| **Smart recording** | Auto‑triggered MPP‑encoded MP4 clips on alert |
| **RTMP streaming** | Push recorded clips via RTMP |
| **Person tracking** | IoU‑based multi‑object tracker (configurable max_age, min_hits) |
| **Behavior analysis** | 6 heuristic labels: approaching/departing/close/stationary/lingering/detected |
| **Frame‑skip inference** | Mode‑aware: WATCH discards skipped frames; ALERT composites every frame, skips NPU only |
| **Performance monitoring** | StatsCollector: capture/inference/record latency, WATCH/ALERT FPS, dropped frame rate |
| **Gyro shake detection** | 3‑axis angular velocity → magnitude → debounce → shaking state |
| **Decoupled modules** | Capture, Inference, Gyro, Pipeline are independent threads |
| **File‑based config** | `.config` key=value format, no recompile needed |
| **RGA fallback** | All RGA operations gracefully degrade to OpenCV CPU paths |

---

## Architecture

```
┌──────────────────────────────────────────────────────────────────┐
│                       main.cpp (entry)                            │
│  1. Load AppConfig singleton (.config file)                       │
│  2. Create Pipeline (Capture + Inference + Gyro + Record + Stream)│
│  3. Start all threads, wait for SIGINT/SIGTERM                    │
└──────────────────────────────────────────────────────────────────┘
                              │
      ┌───────────────────────┼───────────────────────┐
      ▼                       ▼                       ▼
┌───────────┐  ChannelFrame  ┌─────────────────┐  StreamTask  ┌───────────┐
│  Capture  │───FrameBuffer──▶│  InferenceEngine │───callback──▶│ Streaming │
│ & Decode  │  (per channel) │                  │             │ (RTMP)    │
│ 4 channels│                │ Phase 1: parallel│             └───────────┘
└───────────┘                │  NPU detection   │
                             │  (3 NPU cores)   │
┌───────────┐                │                  │
│  Gyro     │───isShaking()─▶│ Phase 2: track + │
│  Reader   │                │  proximity +     │
│ (~20Hz)   │                │  behavior + draw │
└───────────┘                └────────┬────────┘
                                      │
                            InferResult callback
                                      ▼
                             ┌───────────────┐
                             │   Pipeline    │
                             │  State Machine│
                             │  + composeGrid│
                             └───────┬───────┘
                                     │ ALERT: composite frame
                                     ▼
                             ┌───────────────┐
                             │   Recording   │
                             │  MPP enc +    │
                             │  FFmpeg MP4   │
                             └───────────────┘
```

### Multi‑NPU Parallel Inference

```
┌────────────────────────────────────────────┐
│         InferenceEngine::inferLoop()        │
│                                             │
│  Phase 1: Collect frames from 4 channels    │
│    channel 0 ──► round-robin ──► NPU Core 0 │
│    channel 1 ──► round-robin ──► NPU Core 1 │
│    channel 2 ──► round-robin ──► NPU Core 2 │
│    channel 3 ──► round-robin ──► NPU Core 0 │──► dpool::ThreadPool (4 threads)
│         │         (mutex per detector)       │
│         └──────── 3 futures pending ────────┘
│                                             │
│  Phase 2: Collect futures, sequential       │
│    per-channel: track → proximity →         │
│    behavior → draw boxes → callback         │
└────────────────────────────────────────────┘
```

Each NPU core has its **own** `rknn_context` (separate `rknn_init` + `rknn_set_core_mask`), loaded with the same `person_detect.rknn` model. The 4th channel round‑robins to the first available core, blocked by mutex until that core is free.

**Mode‑aware frame‑skip:** The InferenceEngine receives `setAlertMode(bool)` from the Pipeline state machine:
- **WATCH** — Only `1/watch_frame_skip` frames get NPU inference + callback. Skipped frames are discarded entirely (no callback, no compose).
- **ALERT** — Only `1/alert_frame_skip` frames get NPU inference, but **every frame** triggers a callback. Skipped frames reuse the most recent detection results (cached track positions and behavior labels appended to the current raw frame). This ensures recording is continuous at full FPS while NPU workload is configurable.

### Hardware Acceleration Stack

```
MPP decode  →  RGA (YUV→BGR)  →  RGA (resize+RGB)  →  NPU (rknn_run) × 3 cores
  (H.264)       (stream_loader)      (rknn_detector)       (parallel inference)

RGA (4 × 640→540 tile)  →  MPP encode (H.264)  →  FFmpeg MP4 / RTMP
  (pipeline composeGrid)     (recorder/pusher)        (output)
```

### Thread Model

| Thread | Count | Role |
|--------|-------|------|
| Capture | 1 per channel | Demux + MPP decode + RGA YUV→BGR → FrameBuffer |
| Inference | 1 main + ThreadPool(4) | Poll channels, dispatch NPU tasks, collect results |
| NPU worker | Pool threads, ≤3 active | Run `rknn_run()` on assigned NPU core (mutex‑protected) |
| Gyro reader | 1 (optional) | Read `/dev/input/eventX` at ~20Hz, update shaking state |
| Stream pusher | 1 | Blocking wait on StreamTask queue, FFmpeg RTMP push |
| Main | 1 | Wait for exit signal |

### Decoupling Strategy

| Boundary | Mechanism | Communication |
|----------|-----------|-------------|
| Capture ↔ Inference | `FrameBuffer<ChannelFrame>` (bounded blocking queue) | Producer‑consumer, back‑pressure |
| Inference → Pipeline | Callback (`std::function<void(InferResult)>`) | Synchronous notification per frame per channel |
| Gyro → Pipeline | `GyroReader::isShaking()` (atomic bool) | Lock‑free poll in `onInferResult()` |
| Pipeline → Recording | `Recorder::write(cv::Mat)` | Direct call during ALERT |
| Pipeline → Streaming | `FrameBuffer<StreamTask>` (file‑path queue) | Push file path, wake streaming thread |
| Config ↔ All modules | `AppConfig` singleton | Read‑only after load |

---

## Data Flow

```
Per‑frame journey (CAMERA mode, one channel):

① FFmpeg demux        RTSP → av_read_frame → AVPacket (H.264)
② MPP HW decode       → NV12 DMA frame
③ RGA YUV→BGR         → cv::Mat BGR (1920×1080) → FrameBuffer[ch]

④ CaptureManager::tryGetFrame(ch)  →  ChannelFrame received
⑤ [Phase 1 — ThreadPool] RGA preprocess 1920×1080→640×640 BGR→RGB
⑥ [Phase 1 — ThreadPool] NPU rknn_run on assigned core → float tensor
⑦ [Phase 1 — ThreadPool] Postprocess: NMS + coord map → DetectResult

⑧ [Phase 2 — main thread] convertDetections → std::vector<Track>
⑨ [Phase 2 — main thread] IoU tracker update
⑩ [Phase 2 — main thread] Proximity (bbox area ratio)
⑪ [Phase 2 — main thread] Behavior (approach speed analysis)
⑫ [Phase 2 — main thread] Draw boxes on 640×640 display frame

⑬ Pipeline::onInferResult(result):
      check result.alert_triggered   (person close)
      check gyro_reader_->isShaking() (vehicle shaking)
      should_alert = person OR shake

⑭ WATCH: store frame; if should_alert → enterAlert()
⑮ ALERT: every frame → composeGrid (4×640×640 → RGA tile → 1280×1080) + Recorder.write(composite);
      refresh timestamp if should_alert (person close OR gyro shaking);
      Note: NPU inference may be skipped per alert_frame_skip (cached detections reused),
      but compose + record always runs on every frame for smooth full‑FPS recording.
      if shouldExitAlert (no person + no shake for alert_hold_time_ms) → exitAlert()

⑯ exitAlert: MPP encode flush → FFmpeg MP4 mux → StreamPusher RTMP push (or TCP FileSender)
```

---

## Project Structure

```
low_power_detection/
├── README.md
├── LICENSE
├── change.log                        # Detailed change history
├── CMakeLists.txt                    # Build configuration (C++17, GLOB_RECURSE)
├── script/
│   ├── build.sh                      # Native build script
│   ├── build_rk3588.sh               # Cross-compilation script (aarch64)
│   ├── run.sh                        # Multi-mode launcher
│   └── run_mp4.sh                    # MP4 compatibility wrapper
├── config/
│   ├── default.config                # Default configuration template
│   ├── mp4.config                    # 4-channel MP4 test config
│   └── mp4_one.config                # 1-channel MP4 test config
├── todo.md
│
├── src/
│   ├── main.cpp                      # Entry point: parse args, start Pipeline
│   │
│   ├── config/
│   │   ├── app_config.h              # Singleton: all config fields + parse
│   │   └── app_config.cpp            # .config key=value parser + defaults
│   │
│   ├── capture/
│   │   ├── capture_manager.h/.cpp    # Multi‑channel manager (4 modes)
│   │   ├── stream_loader.h/.cpp      # RTSP: FFmpeg demux + MPP decode + RGA
│   │   ├── file_reader.h/.cpp        # MP4: OpenCV VideoCapture reader
│   │   ├── local_camera_reader.h/.cpp # MIPI/USB: V4L2 capture
│   │   ├── v4l2_capture.h/.cpp       # V4L2 MMAP buffer management
│   │   ├── bgr_frame.h/.cpp          # BGR frame workspace
│   │   └── rga_convert.h/.cpp        # RGA YUV→BGR conversion
│   │
│   ├── inference/
│   │   ├── rknn_detector.h/.cpp      # Single‑core RKNN detector (load→preprocess→infer→NMS)
│   │   ├── tracker.h/.cpp            # IoU multi‑object tracker (per channel)
│   │   └── inference_engine.h/.cpp   # Multi‑NPU orchestrator:
│   │                                   #   3×RknnDetector (Core 0/1/2)
│   │                                   #   Phase 1: ThreadPool parallel dispatch
│   │                                   #   Phase 2: sequential track/proximity/behavior
│   │
│   ├── sensors/
│   │   ├── gyro_reader.h             # Gyro reader: device scan + calibration + read loop
│   │   └── gyro_reader.cpp           # Shaking detection: magnitude + debounce state machine
│   │
│   ├── analysis/
│   │   ├── proximity.h/.cpp          # BBox area ratio + linear regression → close/far
│   │   └── behavior.h/.cpp           # 6 heuristic labels from track history
│   │
│   ├── recording/
│   │   └── recorder.h/.cpp           # MPP H.264 encode + FFmpeg MP4 mux
│   │
│   ├── streaming/
│   │   └── stream_pusher.h/.cpp      # RTMP pusher (post‑alert MP4 → FFmpeg RTMP)
│   │
│   ├── pipeline/
│   │   └── pipeline.h/.cpp           # Global WATCH/ALERT state machine + RGA 2×2 compose
│   │
│   └── utils/
│       ├── types.h                   # Shared types: Track, ChannelFrame, InferResult, ...
│       ├── frame_buffer.h            # Thread‑safe bounded blocking queue
│       ├── logger.h                  # Timestamped logging macros
│       ├── performance.h             # Per‑stage timing instrumentation
│       ├── memory_pool.hpp           # Pre‑allocated fixed‑size block allocator
│       ├── thread_pool.hpp           # Dynamic worker thread pool (dpool::ThreadPool)
│       ├── dma_alloc.h/.cpp          # DMA32 heap allocator (/dev/dma_heap/...)
│       ├── rga_helper.h/.cpp         # RGA wrapper (resize/cvtColor + CPU fallback)
│       ├── mpp_decoder.h/.cpp        # MPP hardware decoder (rk_mpi)
│       └── mpp_encoder.h/.cpp        # MPP hardware encoder (BGR→YUV RGA + H.264)
│
├── models/
│   └── person_detect.rknn            # YOLOv8 person detection model (640×640)
│
├── docs/
│   └── six_axsis/                    # Gyro sensor reference code (driver interface)
│       ├── gyroApp.c                 # Gyro read example (L3G4200D / SH3001)
│       ├── accelApp.c                # Accelerometer read example
│       ├── sh3001.h                  # SH3001 register definitions
│       ├── sh3001_gyro.c             # SH3001 gyro driver
│       └── sh3001_acc.c             # SH3001 accelerometer driver
│
└── thirdparty/                       # Third‑party libraries (symlinks to SDK)
    ├── rknn/                         # librknn_api.so, librknnrt.so
    ├── mpp/                          # librockchip_mpp.so
    ├── rga/                          # librga.so
    ├── ffmpeg-lite/                  # libavcodec, libavformat, libavutil
    └── opencv4-1/                    # libopencv_core, imgproc, videoio
```

---

## Quick Start

### Prerequisites

- **Hardware**: Rockchip RK3588 development board
- **Software**: Linux (aarch64), C++17 compiler, CMake 3.10+
- **Libraries**: RKNN, MPP, RGA, FFmpeg‑lite, OpenCV 4.x
- **Devices**: `/dev/rknpu`, `/dev/mpp_service`, `/dev/rga`, `/dev/dma_heap/system-uncached-dma32`
- **Gyro (optional)**: `/dev/gyrosensor`, `/sys/class/sensor_class/gyro_calibration`, `/dev/input/event*` with name "gyro"

### 1. Clone

```bash
git clone https://github.com/Hww76/lowpower_detection.git
cd low_power_detection
```

### 2. Setup Third‑party Libraries

Create symlinks in `thirdparty/` pointing to your SDK paths:

```bash
ln -s /path/to/rknn_api          thirdparty/rknn
ln -s /path/to/mpp               thirdparty/mpp
ln -s /path/to/rga               thirdparty/rga
ln -s /path/to/ffmpeg-lite       thirdparty/ffmpeg-lite
ln -s /path/to/opencv4-1         thirdparty/opencv4-1
```

### 3. Place Model

```bash
cp /path/to/your_person_detect.rknn models/person_detect.rknn
```

### 4. Edit Configuration

```bash
# For 4× RTSP cameras: edit camera0_url ~ camera3_url
# For 4× MP4 files (offline testing):
#   camera{N}_mode = file
#   camera{N}_url  = video/test{N}.mp4
# For gyro shake detection:
#   gyro_enabled = true
```

### 5. Build

```bash
./script/build_rk3588.sh                  # cross-compile for RK3588 aarch64
# or natively on the device:
mkdir build && cd build && cmake .. -DCMAKE_BUILD_TYPE=Release && make -j$(nproc)
```

### 6. Run

```bash
# Default config
./script/run.sh

# 4 MP4 files (offline test)
./script/run.sh --mp4

# MIPI camera with gyro shake detection
./script/run.sh --mipi --gyro

# Custom config
./low_power_detection -c /path/to/my.config
```

---

## Configuration

See [default.config](config/default.config) for all available options.

### Capture Modes

```ini
# RTSP camera (MPP hardware decode)
camera0_mode = camera
camera0_url = rtsp://admin:pass@192.168.1.101:554/stream

# Local MP4 file (CPU soft decode, for offline testing)
camera1_mode = file
camera1_url = video/test1.mp4

# MIPI camera (V4L2 raw capture)
camera2_mode = mipi
camera2_url = /dev/video44
camera2_width = 3840
camera2_height = 2160
camera2_pixel_format = nv12

# USB camera (V4L2 raw capture)
camera3_mode = usb
camera3_url = /dev/video81
camera3_pixel_format = yuyv
```

### Key Parameters

| Parameter | Default | Description |
|-----------|---------|-------------|
| `img_size` | 640 | NPU model input size (640×640) |
| `conf_threshold` | 0.4 | Detection confidence threshold |
| `nms_threshold` | 0.45 | NMS IoU threshold |
| `proximity_area_ratio` | 0.12 | BBox area > 12% → "close" |
| `alert_hold_time_ms` | 2000 | Ms without any trigger before exiting ALERT |
| `watch_frame_skip` | 10 | NPU infer every Nth frame in WATCH (discards rest) |
| `alert_frame_skip` | 5 | NPU infer every Nth frame in ALERT (non‑inferred frames still composite+record) |
| `tracker_max_age` | 5 | Max consecutive misses before deleting a track (in inference frames) |
| `tracker_min_hits` | 2 | Min consecutive hits before confirming a track |
| `output_width` | 1280 | 2×2 composite width (2 × 640 tile) |
| `output_height` | 1080 | 2×2 composite height (2 × 540 tile) |
| `stream_bitrate` | 2000000 | Recording/push bitrate (2 Mbps) |
| `enable_rtmp` | true | Enable RTMP streaming after alert |
| `npu_core_mask` | 0 | NPU core: 0=auto (3‑core parallel), 1~3=specific core |

### Gyro Shake Detection Parameters

| Parameter | Default | Description |
|-----------|---------|-------------|
| `gyro_enabled` | false | Enable gyroscope shake detection |
| `gyro_shake_threshold` | 15.0 | Angular velocity magnitude threshold (°/s) |
| `gyro_shake_confirm_ms` | 200 | How long magnitude must stay above threshold to confirm shaking |
| `gyro_shake_quiet_ms` | 2000 | How long magnitude must stay below threshold to end shaking |
| `gyro_device` | (auto) | Manual input device path (empty = auto‑scan `/dev/input/event*`) |
| `gyro_misc_device` | `/dev/gyrosensor` | Misc control device for sensor enable/disable |
| `gyro_calib_sysfs` | `/sys/class/sensor_class/gyro_calibration` | Calibration sysfs node |

---

## Build from Source

### Cross‑compilation (for RK3588)

```bash
./script/build_rk3588.sh                                    # Release build
./script/build_rk3588.sh --tests                            # Build with tests
./script/build_rk3588.sh --clean --tests                    # Clean build with tests

# Manual cmake invocation:
cmake .. \
  -DCMAKE_SYSTEM_NAME=Linux \
  -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_C_COMPILER=/path/to/aarch64-none-linux-gnu-gcc \
  -DCMAKE_CXX_COMPILER=/path/to/aarch64-none-linux-gnu-g++ \
  -DCMAKE_BUILD_TYPE=Release \
  -DTHIRD_PARTY_ROOT=../thirdparty \
  -DRKNN_PATH=../thirdparty/rknn \
  -DMPP_PATH=../thirdparty/mpp \
  -DRGA_PATH=../thirdparty/rga \
  -DFFMPEG_PATH=../thirdparty/ffmpeg-lite \
  -DOPENCV_PATH=../thirdparty/opencv4-1
make -j$(nproc)
```

### Dependencies

| Library | Purpose | Source |
|---------|---------|--------|
| `librknnrt.so` | NPU runtime (3‑core parallel inference) | Rockchip SDK |
| `librockchip_mpp.so` | HW codec (H.264 decode + encode) | Rockchip SDK |
| `librga.so` | HW image processing (resize/cvtcolor/compose) | Rockchip SDK |
| `ffmpeg-lite` | Demux RTSP/RTMP, MP4 mux, RTMP push | Rockchip SDK / self‑build |
| OpenCV 4.x | Image processing, VideoCapture (FILE mode) | Rockchip SDK / self‑build |
| pthread, dl | Threading, dynamic load | System |

---

## Testing

> Module tests · Stress tests · Hyperparameter sweep — all run on the RK3588 device (not cross‑compiled).

### Build Tests

```bash
./script/build_rk3588.sh --tests
# or: cd build && cmake .. -DBUILD_TESTS=ON && make -j$(nproc)
```

Seven test targets will be built under `build/test/`.

### Module Tests

Verify individual modules in isolation.

| Test | What It Covers |
|------|---------------|
| `./test_capture <mp4> [frames]` | FileReader: open, read N frames, loop, stop |
| `./test_encoder [w] [h] [frames] [kbps]` | MppEncoder: init, encode, header, error handling |
| `./test_inference <model.rknn> [mp4] [frames]` | RknnDetector: model load, single‑frame infer, latency stats |
| `./test_recorder [frames] [w] [h]` | Recorder: init, start/write/stop cycle, repeated cycles |

### Stress Tests

Sustained load to validate throughput and resource stability.

| Test | What It Covers |
|------|---------------|
| `./test_capture_stress <mp4> [ch] [sec]` | N‑channel concurrent FileReader read, frame integrity, actual FPS vs target |
| `./test_encoder_stress [n] [w] [h] [kbps]` | MppEncoder sustained 1000+ frame encode, latency distribution (p50/p95/p99), GOP, bitrate |

### Hyperparameter Sweep

Cartesian‑product traversal of detection thresholds to find the optimal parameter set.

```bash
./test_param_sweep <mp4_file> [max_combinations]
```

**Swept parameters:**

| Parameter | Values | Count |
|-----------|--------|-------|
| `conf_threshold` | 0.20, 0.30, 0.40, 0.50 | 4 |
| `proximity_area_ratio` | 0.05, 0.08, 0.12, 0.15, 0.20 | 5 |
| `watch_frame_skip` | 5, 10, 15 | 3 |
| `nms_threshold` | 0.30, 0.45, 0.60 | 3 |

Total: **72 combinations** (~24 minutes for a 15‑second video).

**Outputs:**
- `param_sweep_log.csv` — per‑combination row: parameters, `alert_triggered` (YES/NO), alert count, generated video file list, run duration
- Console summary — alert rate grouped by each parameter + top‑5 easiest‑to‑trigger combos

---

## Roadmap

- [x] Project skeleton & architecture design
- [x] Config singleton with `.config` parser
- [x] Thread‑safe utilities (FrameBuffer, MemoryPool, ThreadPool, Logger)
- [x] Header interfaces for all modules
- [x] DMA allocator + RGA helper (hardware resize/cvtColor wrapper)
- [x] MPP decoder + encoder (hardware H.264 codec)
- [x] StreamLoader (FFmpeg + MPP) + FileReader (OpenCV) + V4L2 capture (MIPI/USB)
- [x] RKNN NPU detector (RGA preprocess + YOLOv8 NMS)
- [x] Multi‑NPU parallel inference (3×RknnDetector on Core 0/1/2, ThreadPool dispatch)
- [x] Tracker (IoU) + Proximity + Behavior analysis
- [x] InferenceEngine (two‑phase parallel detect → sequential post‑process)
- [x] Pipeline state machine (global WATCH ↔ ALERT, person OR shake trigger)
- [x] RGA 2×2 composition (4×640×640 → 1280×1080)
- [x] Recorder (MPP encode + FFmpeg MP4 mux)
- [x] StreamPusher (FFmpeg RTMP push)
- [x] Gyro shake detection (SH3001/L3G4200D via Linux input subsystem)
- [x] `run.sh` multi‑mode launcher (mp4/mipi/usb/mixed/sweep + --gyro)
- [x] Module tests + stress tests + hyperparameter sweep (7 test targets)
- [x] WATCH/ALERT configurable frame‑skip (watch_frame_skip + alert_frame_skip)
- [x] Tracker zombie‑track fix (configurable max_age/min_hits, reset on zero detections)
- [x] Performance monitoring (StatsCollector: latency percentiles, per‑state FPS, drop rate)
- [ ] End‑to‑end integration test on RK3588

---

## License

This project is licensed under the MIT License. See [LICENSE](LICENSE) for details.

---

# Low Power Detection

> 中文 | [English](#low-power-detection)

低功耗智能检测系统 — 低帧率值守，有人靠近**或车身晃动**时自动切换高帧率录像 + 行为分析。支持 **4 路 2×2 合成录像**，全硬件加速 (MPP + RGA + 三核 NPU 并行)。

## 概述

**Low Power Detection** 是一个面向瑞芯微 **RK3588** 嵌入式平台的 C++ 智能监控管道。支持 4 路视频采集（RTSP 摄像头、MIPI/USB V4L2 或本地 MP4 文件）、**三核 NPU 并行**人体检测、陀螺仪晃动检测、自动告警录像 — 聚焦低功耗与模块化架构。

### 状态机

```
  ┌──────────┐  有人靠近 OR 晃动    ┌──────────┐
  │  WATCH   │ ──────────────────▶   │  ALERT   │
  │ 值守     │                       │ 报警     │
  │ skip=10* │   ◀───────────────── │ skip=5*  │
  │ ~3 fps   │  无人 + 无晃动 持续   │ ~25 fps  │
  └──────────┘  hold_time ms          └──────────┘
   * 由 watch_frame_skip              * 由 alert_frame_skip
     配置                             配置 (NPU 跳帧, 但每帧都合成+录制)
```

- **WATCH** — 低帧率监控，每 `watch_frame_skip` 帧推理一次（默认每 10 帧），降低 NPU 功耗。跳过的帧直接丢弃（无回调）。
- **ALERT** — 全帧率录像：**每一帧**都触发 2×2 合成 + MPP 编码 + MP4 录制。NPU 推理可按 `alert_frame_skip` 跳帧（如每 5 帧推理一次），跳过的帧复用缓存的检测结果。
- **触发条件** — 全局状态：任意通道有人靠近 **或** 陀螺仪检测到晃动 → ALERT；全部通道无靠近 **且** 晃动停止持续 `alert_hold_time_ms` → WATCH

### 告警触发源

| 触发源 | 数据来源 | 检测方式 |
|--------|---------|---------|
| 人体靠近 | NPU 推理 (每通道) | BBox 面积占比 > `proximity_area_ratio` |
| 车身晃动 | SH3001/L3G4200D 陀螺仪 | 三轴角速度合成幅值 > 阈值 |

两个来源均可独立触发和维持 ALERT，只有两者都消失且超过 hold_time 才退出。

## 硬件加速

| 硬件 | 设备 | 用途 |
|------|------|------|
| MPP | `/dev/mpp_service` | H.264 硬解码 + 硬编码 |
| RGA | `/dev/rga` | YUV→BGR 转换 + 推理预处理 (resize+RGB) + 2×2 合成 |
| NPU ×3 | `/dev/rknpu` | YOLOv8 人体检测 (3 核并行, ThreadPool 调度) |
| Gyro | `/dev/input/event*` | 六轴陀螺仪角速度采集 (~20Hz) |

所有 RGA 操作均有 CPU (OpenCV) 自动回退。

## 多 NPU 并行推理

```
InferenceEngine:
  3 个 RknnDetector 实例, 每个绑定独立 NPU 核心 (Core 0/1/2)
  每核加载同一 person_detect.rknn 模型, 独立 rknn_context

  inferLoop:
    Phase 1: 轮询 4 路 FrameBuffer → ThreadPool 并行提交
             4 路 → 3 核心轮询分配 + 互斥锁保护
    Phase 2: 收集检测结果 → 串行跟踪/靠近/行为/画框 (每路独立上下文)
```

## 项目结构

```
src/
├── main.cpp                 # 程序入口 → 解析参数 → 启动 Pipeline
├── config/                  # AppConfig 单例 (.config 解析, 7 类配置项)
├── capture/                 # CaptureManager + StreamLoader + FileReader + V4L2
├── inference/               # RknnDetector + Tracker + InferenceEngine (多 NPU)
├── sensors/                 # GyroReader (陀螺仪读取 + 晃动判定)
├── analysis/                # Proximity 靠近判断 + Behavior 行为分析 (6 种标签)
├── recording/               # Recorder (MPP 编码 + FFmpeg MP4)
├── streaming/               # StreamPusher (RTMP 推流)
├── pipeline/                # 全局 WATCH/ALERT 状态机 + RGA 2×2 合成
└── utils/                   # 公共工具 (DMA, RGA, MPP, FrameBuffer, ThreadPool, ...)
```

## 关键特性

- 4 路独立采集，支持 RTSP/MIPI/USB/MP4 四种模式
- RK3588 **三核 NPU 并行**推理，ThreadPool 调度，3 个 RknnDetector 实例
- MPP 硬件编解码，H.264/H.265 低功耗
- **模式感知跳帧推理**：WATCH 丢弃跳帧，ALERT 每帧合成录制、仅跳过 NPU（可配置间隔）
- **性能监控**：StatsCollector 采集/推理/录制延迟百分位、分状态 FPS、丢帧率
- **陀螺仪晃动检测**：三轴角速度 → 幅值 → 去抖 → 与人体检测联动
- WATCH/ALERT 双模式（可配置 `watch_frame_skip` + `alert_frame_skip`），有人靠近 **或** 晃动 → 立即 ALERT，无人+无晃动 hold_time → WATCH
- 模块解耦：采集、推理、陀螺仪、推流独立线程，通过 FrameBuffer/回调 通信
- 文件配置：.config 格式，无需重新编译
- `./script/run.sh` 多模式启动器：mp4/mipi/usb/mixed/sweep + --gyro

## 构建

```bash
./script/build_rk3588.sh                  # 交叉编译 (aarch64)

# 或本地编译：
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)

# 运行
./script/run.sh --mp4                     # 4 路 MP4 离线测试
./script/run.sh --mipi --gyro             # MIPI 摄像头 + 陀螺仪晃动检测
./low_power_detection -c config/default.config
```

## 测试

> 模块测试 · 压力测试 · 超参数扫描 — 全部在 RK3588 设备上运行。

### 编译测试

```bash
./script/build_rk3588.sh --tests
```

### 模块测试

| 测试命令 | 覆盖内容 |
|---------|---------|
| `./test_capture <mp4> [帧数]` | FileReader: 打开文件、读取帧、循环播放、停止 |
| `./test_encoder [宽] [高] [帧数] [码率]` | MppEncoder: 初始化、编码、SPS/PPS 头、错误处理 |
| `./test_inference <模型> [mp4] [帧数]` | RknnDetector: 模型加载、单帧推理、延迟统计 |
| `./test_recorder [帧数] [宽] [高]` | Recorder: 初始化、录制周期、重复循环、防护 |

### 压力测试

| 测试命令 | 覆盖内容 |
|---------|---------|
| `./test_capture_stress <mp4> [路数] [秒]` | N 路 FileReader 并发读取、帧完整性、实际帧率 |
| `./test_encoder_stress [帧数] [宽] [高] [码率]` | MppEncoder 持续编码 1000+ 帧、延迟分布 |

### 超参数扫描

```bash
./test_param_sweep <mp4文件> [最大组合数]
```

**扫描参数：** conf_threshold(4) × proximity_area_ratio(5) × watch_frame_skip(3) × nms_threshold(3) = **72 组合**

## 许可证

MIT License
