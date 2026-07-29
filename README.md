# Low Power Detection

[![Platform](https://img.shields.io/badge/platform-RK3588-orange)](https://www.rock-chips.com/)
[![Language](https://img.shields.io/badge/language-C%2B%2B17-blue)](https://en.cppreference.com/w/cpp/17)
[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)

> **English** | [中文](#low-power-detection-1)

A smart surveillance system that runs in low‑FPS standby mode and automatically switches to high‑FPS recording with real‑time behavior analysis when a person approaches. Features 4‑channel **2×2 composite recording** with full hardware acceleration (MPP + RGA + NPU).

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
- [Roadmap](#roadmap)
- [License](#license)

---

## Overview

**Low Power Detection** is a C++ smart surveillance pipeline designed for the **Rockchip RK3588** embedded platform. It supports 4‑channel video capture (RTSP cameras or local MP4 files), NPU‑accelerated person detection, and automatic alert recording — with a focus on low power consumption and modular architecture.

### State Machine

```
  ┌──────────┐  person approaches    ┌──────────┐
  │  WATCH   │ ──────────────────▶   │  ALERT   │
  │ 值守     │                       │ 报警     │
  │ skip=10  │   ◀────────────────── │ skip=1   │
  │ ~3 fps   │  no person for 2s     │ ~25 fps  │
  └──────────┘                        └──────────┘
                                           │
                               ┌───────────┴───────────┐
                               │  RGA 2x2 compose       │
                               │  4×640x640 → 1280x1080 │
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
```

- **WATCH** — Low‑FPS standby: skips frames, runs inference every 10th frame (~3 fps inference), minimizes NPU/power usage.
- **ALERT** — Full‑FPS vigilance: runs inference on every frame, composes 4‑channel 2×2 grid (1280×1080), records via MPP hardware encoding.
- **Transition** — **Global state**: any channel detects a close person → ALERT. All channels clear for 2s → WATCH.

---

## Features

| Feature | Description |
|---------|-------------|
| **Multi‑channel** | Up to 4 independent camera inputs |
| **Dual capture mode** | RTSP/V4L2 cameras **or** local MP4 files |
| **NPU inference** | Rockchip RKNN NPU acceleration (3‑core) |
| **Hardware codec** | MPP hardware decode (H.264/H.265) + encode |
| **RGA image processing** | Hardware resize, color conversion, 2×2 composition |
| **2×2 composite recording** | 4 channels merged into single 1280×1080 MP4 |
| **Smart recording** | Auto‑triggered MPP‑encoded MP4 clips on alert |
| **RTMP streaming** | Push recorded clips via RTMP |
| **Person tracking** | IoU‑based multi‑object tracker |
| **Behavior analysis** | Heuristic approach/departure/lingering detection |
| **Decoupled modules** | Capture, Inference, Streaming are independent threads |
| **File‑based config** | `.config` key=value format, no recompile needed |
| **RGA fallback** | All RGA operations gracefully degrade to OpenCV CPU paths |

---

## Architecture

```
┌──────────────────────────────────────────────────────────────────┐
│                       main.cpp (entry)                            │
│  1. Load AppConfig singleton (.config file)                       │
│  2. Create Pipeline (Capture + Inference + Record + Stream)       │
│  3. Start all threads, wait for exit signal                       │
└──────────────────────────────────────────────────────────────────┘
                              │
      ┌───────────────────────┼───────────────────────┐
      ▼                       ▼                       ▼
┌───────────┐  ChannelFrame  ┌───────────┐  StreamTask  ┌───────────┐
│  Capture  │───FrameBuffer──▶│ Inference │───FrameBuffer──▶│ Streaming │
│ & Decode  │                │ & Analyze │              │ (RTMP)    │
│ 4 channels│                │  (NPU)    │              │           │
└───────────┘                └─────┬─────┘              └───────────┘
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

### Hardware Acceleration Stack

```
MPP decode  →  RGA (YUV→BGR)  →  RGA (resize+RGB)  →  NPU (rknn_run)
  (H.264)       (stream_loader)      (rknn_detector)       (inference)

RGA (4 × 640→540 tile)  →  MPP encode (H.264)  →  FFmpeg MP4 / RTMP
  (pipeline composeGrid)     (recorder/pusher)        (output)
```

### Decoupling Strategy

| Boundary | Mechanism | Communication |
|----------|-----------|-------------|
| Capture ↔ Inference | `FrameBuffer<T>` (bounded blocking queue) | Producer‑consumer, back‑pressure |
| Inference → Pipeline | Callback (`std::function`) | Synchronous notification per frame |
| Pipeline → Streaming | `FrameBuffer<StreamTask>` (file‑path queue) | Push file path, wake streaming thread |
| Config ↔ All modules | `AppConfig` singleton | Read‑only after load |

---

## Data Flow

```
Per‑frame journey (CAMERA mode):

① FFmpeg demux        RTSP → av_read_frame → AVPacket (H.264)
② MPP HW decode       → NV12 DMA frame
③ RGA YUV→BGR         → cv::Mat BGR (1920×1080) → FrameBuffer[ch]

④ RGA preprocess      1920×1080 → 640×640 BGR → RGA BGR→RGB
⑤ NPU inference        rknn_run → int8 tensor
⑥ Postprocess          NMS + coord map → 640×640 pixel boxes
⑦ Draw boxes           on 640×640 BGR image
⑧ Track + Proximity    IoU + area_ratio analysis

⑨ Pipeline             WATCH: store frame, check close
                       ALERT: composeGrid + Recorder.write

⑩ RGA compose          4 × imresize(640×640 → 640×540 tile)
                        → 2×2 grid 1280×1080 BGR

⑪ MPP HW encode        BGR → RGA YUV420P → H.264 NAL
⑫ FFmpeg mux           H.264 → MP4 file (clips/alert_xxx.mp4)

⑬ RTMP push            (post‑alert) MP4 → RTMP server
```

---

## Project Structure

```
low_power_detection/
├── README.md
├── LICENSE
├── CMakeLists.txt                   # Build configuration
├── default.config                   # Default configuration template
├── todo.md                          # Implementation roadmap (Chinese)
│
├── src/
│   ├── README.md                    # main.cpp flow documentation
│   ├── main.cpp                     # Entry point
│   │
│   ├── config/
│   │   ├── README.md
│   │   ├── app_config.h             # Singleton config (CaptureMode: CAMERA/FILE)
│   │   └── app_config.cpp           # .config file parser
│   │
│   ├── capture/
│   │   ├── README.md
│   │   ├── capture_manager.h/.cpp   # Multi‑channel manager (auto‑select mode)
│   │   ├── stream_loader.h/.cpp     # CAMERA: FFmpeg demux + MPP decode + RGA YUV→BGR
│   │   └── file_reader.h/.cpp       # FILE: OpenCV VideoCapture MP4 reader
│   │
│   ├── inference/
│   │   ├── README.md
│   │   ├── rknn_detector.h/.cpp     # RKNN NPU detector (RGA preprocess + NMS)
│   │   ├── tracker.h/.cpp           # IoU multi‑object tracker
│   │   └── inference_engine.h/.cpp  # Orchestrates detect→track→analyze→draw
│   │
│   ├── analysis/
│   │   ├── README.md
│   │   ├── proximity.h/.cpp         # Proximity (bbox area ratio + linear regression)
│   │   └── behavior.h/.cpp          # Behavior analysis (6 heuristic labels)
│   │
│   ├── recording/
│   │   ├── README.md
│   │   └── recorder.h/.cpp          # MPP H.264 encode + FFmpeg MP4 mux
│   │
│   ├── streaming/
│   │   ├── README.md
│   │   └── stream_pusher.h/.cpp     # RTMP pusher (read MP4 → FFmpeg RTMP)
│   │
│   ├── pipeline/
│   │   ├── README.md
│   │   └── pipeline.h/.cpp          # Global WATCH/ALERT state machine + RGA 2x2 compose
│   │
│   └── utils/
│       ├── README.md
│       ├── types.h                  # Shared data types (Track, ChannelFrame, ...)
│       ├── frame_buffer.h           # Thread‑safe bounded blocking queue
│       ├── logger.h                 # Timestamped logging macros
│       ├── performance.h            # Performance timer
│       ├── memory_pool.hpp          # Pre‑allocated memory pool
│       ├── thread_pool.hpp          # Worker thread pool
│       ├── dma_alloc.h/.cpp         # DMA32 heap allocator (/dev/dma_heap/...)
│       ├── rga_helper.h/.cpp        # RGA hardware wrapper (resize/cvtColor + fallback)
│       ├── mpp_decoder.h/.cpp       # MPP hardware decoder (rk_mpi)
│       └── mpp_encoder.h/.cpp       # MPP hardware encoder (BGR→YUV RGA + H.264)
│
├── models/                          # RKNN model files
└── third_party/                     # Third‑party libraries (symlinks)
    ├── rknn/
    ├── mpp/
    ├── rga/
    ├── ffmpeg-lite/
    └── opencv4-1/
```

---

## Quick Start

### Prerequisites

- **Hardware**: Rockchip RK3588 development board
- **Software**: Linux (aarch64), C++17 compiler, CMake 3.10+
- **Libraries**: RKNN, MPP, RGA, FFmpeg‑lite, OpenCV 4.x
- **Devices**: `/dev/rknpu`, `/dev/mpp_service`, `/dev/rga`, `/dev/dma_heap/system-uncached-dma32`

### 1. Clone

```bash
git clone https://github.com/Hww76/lowpower_detection.git
cd low_power_detection
```

### 2. Setup Third‑party Libraries

Create symlinks in `third_party/` pointing to your SDK paths:

```bash
ln -s /path/to/rknn_api          third_party/rknn
ln -s /path/to/mpp               third_party/mpp
ln -s /path/to/rga               third_party/rga
ln -s /path/to/ffmpeg-lite       third_party/ffmpeg-lite
ln -s /path/to/opencv4-1         third_party/opencv4-1
```

Or set environment variables: `RKNN_API_PATH`, `MPP_PATH`, `RGA_PATH`, `FFMPEG_ROOT`, `OPENCV_ROOT`.

### 3. Place Model

```bash
cp /path/to/your_person_detect.rknn models/person_detect.rknn
```

### 4. Edit Configuration

```bash
# For 4× RTSP cameras: edit camera0_url ~ camera3_url
# For 4× MP4 files (offline testing):
#   camera{N}_mode = file
#   camera{N}_url  = assets/videos/channel{N}.mp4
```

### 5. Build

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

### 6. Run

```bash
./lowpower_detection                          # uses default.config
./lowpower_detection -c /path/to/my.config    # custom config
```

---

## Configuration

See [default.config](default.config) for all available options.

### Capture Modes

```ini
# RTSP camera (MPP hardware decode)
camera0_mode = camera
camera0_url = rtsp://admin:pass@192.168.1.101:554/stream

# Local MP4 file (CPU soft decode, for offline testing)
camera1_mode = file
camera1_url = assets/videos/channel1.mp4
```

### Key Parameters

| Parameter | Default | Description |
|-----------|---------|-------------|
| `img_size` | 640 | NPU model input size |
| `proximity_area_ratio` | 0.12 | BBox area > 12% → "close" |
| `alert_hold_time_ms` | 2000 | Ms without person before exiting ALERT |
| `watch_frame_skip` | 10 | Infer every 10th frame in WATCH |
| `output_width` | 1280 | 2×2 composite width (2 × 640 tile) |
| `output_height` | 1080 | 2×2 composite height (2 × 540 tile) |
| `stream_bitrate` | 2000000 | Recording/push bitrate (2 Mbps) |
| `enable_rtmp` | true | Enable RTMP streaming after alert |
| `npu_core_mask` | 0 | NPU core: 0=auto, 1~3=specific core |

---

## Build from Source

### Cross‑compilation (for RK3588)

```bash
cmake .. \
  -DCMAKE_TOOLCHAIN_FILE=/path/to/aarch64-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DRKNN_API_PATH=/path/to/rknn \
  -DMPP_PATH=/path/to/mpp \
  -DRGA_PATH=/path/to/rga \
  -DFFMPEG_ROOT=/path/to/ffmpeg-lite \
  -DOPENCV_ROOT=/path/to/opencv4-1
make -j$(nproc)
```

### Dependencies

| Library | Purpose | Source |
|---------|---------|--------|
| `librknnrt.so` | NPU runtime | Rockchip SDK |
| `librockchip_mpp.so` | HW codec | Rockchip SDK |
| `librga.so` | HW image processing (resize/cvtcolor/compose) | Rockchip SDK |
| `ffmpeg-lite` | Demux RTSP/RTMP, MP4 mux, RTMP push | Rockchip SDK / self‑build |
| OpenCV 4.x | Image processing, VideoCapture (FILE mode) | Rockchip SDK / self‑build |
| pthread, dl | Threading, dynamic load | System |

---

## Testing

> Module tests · Stress tests · Hyperparameter sweep — all run on the RK3588 device (not cross‑compiled).

### Build Tests

```bash
cd build
cmake .. -DBUILD_TESTS=ON
make -j$(nproc)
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

Cartesian‑product traversal of detection thresholds to find the optimal parameter set for a given MP4 input.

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
- [x] StreamLoader (FFmpeg + MPP) + FileReader (OpenCV)
- [x] RKNN NPU detector (RGA preprocess + YOLOv8 NMS)
- [x] Tracker (IoU) + Proximity + Behavior analysis
- [x] InferenceEngine (orchestrate per‑channel pipeline)
- [x] Pipeline state machine (global WATCH ↔ ALERT)
- [x] RGA 2×2 composition (4×640×640 → 1280×1080)
- [x] Recorder (MPP encode + FFmpeg MP4 mux)
- [x] StreamPusher (FFmpeg RTMP push)
- [x] All subdirectory README.md documentation
- [ ] End‑to‑end integration test on RK3588
- [ ] Performance benchmarking & optimization

Detailed plan (Chinese): [todo.md](todo.md)

---

## License

This project is licensed under the MIT License. See [LICENSE](LICENSE) for details.

---

# Low Power Detection

> 中文 | [English](#low-power-detection)

低功耗智能检测系统 — 低帧率值守，有人靠近时自动切换高帧率录像 + 行为分析。支持 **4 路 2×2 合成录像**，全硬件加速 (MPP + RGA + NPU)。

## 概述

**Low Power Detection** 是一个面向瑞芯微 **RK3588** 嵌入式平台的 C++ 智能监控管道。支持 4 路视频采集（RTSP 摄像头或本地 MP4 文件）、NPU 加速人体检测、自动告警录像 — 聚焦低功耗与模块化架构。

**状态机**：WATCH（低帧率值守，每 10 帧推理一次）↔ ALERT（全帧率 2×2 合成录像，MPP 编码 1280×1080 MP4）。全局状态：任意通道检测到靠近→ALERT，全部通道无人 2s→WATCH。

## 硬件加速

| 硬件 | 设备 | 用途 |
|------|------|------|
| MPP | `/dev/mpp_service` | H.264 硬解码 + 硬编码 |
| RGA | `/dev/rga` | YUV→BGR 转换 + 推理预处理 (resize+RGB) + 2×2 合成 |
| NPU | `/dev/rknpu` | YOLOv8 人体检测推理 |

所有 RGA 操作均有 CPU (OpenCV) 自动回退。

## 项目结构

```
src/
├── main.cpp                 # 程序入口 → 启动全管线
├── config/                  # AppConfig 单例 (.config 解析)
├── capture/                 # CaptureManager + StreamLoader + FileReader
├── inference/               # RknnDetector + Tracker + InferenceEngine
├── analysis/                # Proximity 靠近判断 + Behavior 行为分析
├── recording/               # Recorder (MPP 编码 + FFmpeg MP4)
├── streaming/               # StreamPusher (RTMP 推流)
├── pipeline/                # 全局状态机 + RGA 2×2 合成
└── utils/                   # 公共工具 (DMA, RGA, MPP, FrameBuffer, ...)
```

每个子目录包含 `README.md` 详细说明。

## 关键特性

    4 路独立采集，支持 RTSP 摄像头和 MP4 文件两种模式
    RKNN NPU 推理，利用 RK3588 三核 NPU
    MPP 硬件编解码，H.264/H.265 低功耗
    WATCH/ALERT 双模式，WATCH→ALERT 立即切换，ALERT→WATCH 时间防抖 (2s)
    模块解耦：采集、推理、推流独立线程，通过 FrameBuffer 通信
    文件配置：.config 格式，无需重新编译


## 构建

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
./lowpower_detection -c ../default.config
```

## 测试

> 模块测试 · 压力测试 · 超参数扫描 — 全部在 RK3588 设备上运行。

### 编译测试

```bash
cd build
cmake .. -DBUILD_TESTS=ON
make -j$(nproc)
```

会在 `build/test/` 下生成 7 个测试可执行文件。

### 模块测试

验证各模块独立功能。

| 测试命令 | 覆盖内容 |
|---------|---------|
| `./test_capture <mp4> [帧数]` | FileReader: 打开文件、读取帧、循环播放、停止 |
| `./test_encoder [宽] [高] [帧数] [码率]` | MppEncoder: 初始化、编码、SPS/PPS 头、错误处理 |
| `./test_inference <模型> [mp4] [帧数]` | RknnDetector: 模型加载、单帧推理、延迟统计 |
| `./test_recorder [帧数] [宽] [高]` | Recorder: 初始化、录制周期、重复循环、防护 |

### 压力测试

持续负载以验证吞吐量和资源稳定性。

| 测试命令 | 覆盖内容 |
|---------|---------|
| `./test_capture_stress <mp4> [路数] [秒]` | N 路 FileReader 并发读取、帧完整性、实际帧率 |
| `./test_encoder_stress [帧数] [宽] [高] [码率]` | MppEncoder 持续编码 1000+ 帧、延迟分布 (p50/p95/p99)、GOP、码率 |

### 超参数扫描

笛卡尔积遍历检测阈值，为给定 MP4 输入找到最优参数组合。

```bash
./test_param_sweep <mp4文件> [最大组合数]
```

**扫描参数：**

| 参数 | 值 | 数量 |
|------|-----|------|
| `conf_threshold` | 0.20, 0.30, 0.40, 0.50 | 4 |
| `proximity_area_ratio` | 0.05, 0.08, 0.12, 0.15, 0.20 | 5 |
| `watch_frame_skip` | 5, 10, 15 | 3 |
| `nms_threshold` | 0.30, 0.45, 0.60 | 3 |

共 **72 种组合**（15 秒视频约需 24 分钟）。

**输出：**
- `param_sweep_log.csv` — 每行一个组合: 参数值、`alert_triggered` (YES/NO)、ALERT 次数、生成的录像文件列表、运行时长
- 终端摘要 — 按各参数分组统计 ALERT 触发率 + Top‑5 最易触发组合

## 许可证

MIT License
