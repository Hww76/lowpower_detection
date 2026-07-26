# Low Power Detection

[![Platform](https://img.shields.io/badge/platform-RK3588-orange)](https://www.rock-chips.com/)
[![Language](https://img.shields.io/badge/language-C%2B%2B17-blue)](https://en.cppreference.com/w/cpp/17)
[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)

> **English** | [中文](#low-power-detection-1)

A smart surveillance system that runs in low‑FPS standby mode and automatically switches to high‑FPS recording with real‑time behavior analysis when a person approaches. Upon departure, it saves the footage and reverts to low‑FPS monitoring.

---

## Table of Contents

- [Overview](#overview)
- [Features](#features)
- [Architecture](#architecture)
- [Project Structure](#project-structure)
- [Quick Start](#quick-start)
- [Configuration](#configuration)
- [Build from Source](#build-from-source)
- [Roadmap](#roadmap)
- [License](#license)

---

## Overview

**Low Power Detection** is a C++ smart surveillance pipeline designed for the **Rockchip RK3588** embedded platform. It supports 4‑channel video capture (RTSP cameras or local MP4 files), NPU‑accelerated person detection, and automatic alert recording — all with a focus on low power consumption and modular architecture.

### State Machine

```
  ┌──────────┐  person approaches    ┌──────────┐
  │  WATCH   │ ──────────────────▶   │  ALERT   │
  │ 值守     │                       │ 报警     │
  │ skip=10  │   ◀────────────────── │ skip=1   │
  │ ~3 fps   │  no person for 2s     │ ~25 fps  │
  └──────────┘                        └──────────┘
                                           │
                                     ┌─────┴─────┐
                                     │  Record   │
                                     │  to MP4   │
                                     └───────────┘
                                           │
                                     ┌─────┴─────┐
                                     │  RTMP     │
                                     │  Push     │
                                     └───────────┘
```

- **WATCH** — Low‑FPS standby: skips frames, runs inference every 10th frame (~3 fps inference), minimizes NPU/power usage.
- **ALERT** — Full‑FPS vigilance: runs inference on every frame, records video to MP4, analyzes behavior.
- **Transition** — Triggered by person proximity (bbox area > 12% of frame). WATCH→ALERT is immediate (no cooldown). ALERT→WATCH requires 2 seconds of no person detected (time‑based hysteresis).

---

## Features

| Feature | Description |
|---------|-------------|
| **Multi‑channel** | Up to 4 independent camera inputs |
| **Dual capture mode** | RTSP/V4L2 cameras **or** local MP4 files |
| **NPU inference** | Rockchip RKNN NPU acceleration (3‑core) |
| **Hardware codec** | MPP hardware decode (H.264/H.265) + encode |
| **Smart recording** | Auto‑triggered MP4 clip recording on alert |
| **RTMP streaming** | Push recorded clips via RTMP with MPP HW encode |
| **Person tracking** | IoU‑based multi‑object tracker |
| **Behavior analysis** | Heuristic approach/departure/lingering detection |
| **Decoupled modules** | Capture, Inference, Streaming are independent threads |
| **File‑based config** | `.config` key=value format, no recompile needed |
| **Zero‑copy paths** | RGA hardware for resize & color conversion |

---

## Architecture

```
┌─────────────────────────────────────────────────────────────┐
│                       main.cpp (entry)                       │
│  1. Load AppConfig singleton (.config file)                  │
│  2. Create Pipeline (Capture + Inference + Record + Stream)  │
│  3. Start all threads, wait for exit signal                  │
└─────────────────────────────────────────────────────────────┘
                              │
      ┌───────────────────────┼───────────────────────┐
      ▼                       ▼                       ▼
┌───────────┐  ChannelFrame  ┌───────────┐  StreamTask  ┌───────────┐
│  Capture  │───FrameBuffer──▶│ Inference │───StreamQ───▶│ Streaming │
│ & Decode  │                │ & Analyze │              │ (RTMP)    │
│ 4 channels│                │  (NPU)    │              │           │
└───────────┘                └─────┬─────┘              └───────────┘
                                   │
                            ALERT: write
                                   ▼
                            ┌───────────┐
                            │ Recording │
                            │ (MP4)     │
                            └───────────┘
```

### Decoupling Strategy

| Boundary | Mechanism | Communication |
|----------|-----------|-------------|
| Capture ↔ Inference | `FrameBuffer<T>` (bounded blocking queue) | Producer‑consumer, back‑pressure |
| Inference ↔ Streaming | `FrameBuffer<StreamTask>` (file‑path queue) | Push file path, wake streaming thread |
| Config ↔ All modules | `AppConfig` singleton | Read‑only after load |

---

## Project Structure

```
low_power_detection/
├── README.md
├── main.cpp                         # Entry point
├── CMakeLists.txt                   # Build configuration
├── default.config                   # Default configuration template
├── todo.md                          # Implementation roadmap (Chinese)
│
├── src/
│   ├── config/
│   │   └── app_config.h/.cpp       # Singleton config (CaptureMode: CAMERA/FILE)
│   ├── capture/
│   │   ├── stream_loader.h         # Camera mode: FFmpeg + MPP decode
│   │   ├── file_reader.h           # File mode: OpenCV VideoCapture ★
│   │   └── capture_manager.h       # Multi‑channel manager (auto‑select mode)
│   ├── inference/
│   │   ├── rknn_detector.h         # RKNN NPU model wrapper
│   │   ├── tracker.h               # IoU multi‑object tracker
│   │   └── inference_engine.h      # Orchestrates detect→track→analyze
│   ├── analysis/
│   │   ├── proximity.h             # Proximity detection (bbox area ratio)
│   │   └── behavior.h              # Behavior analysis (heuristic rules)
│   ├── recording/
│   │   └── recorder.h              # MP4 recorder (OpenCV VideoWriter)
│   ├── streaming/
│   │   └── stream_pusher.h         # RTMP pusher (MPP encode + FFmpeg mux)
│   ├── pipeline/
│   │   └── pipeline.h/.cpp         # WATCH/ALERT state machine
│   └── utils/
│       ├── types.h                 # Shared data types
│       ├── frame_buffer.h          # Thread‑safe bounded queue
│       ├── memory_pool.hpp         # Pre‑allocated memory pool
│       ├── thread_pool.hpp         # Worker thread pool
│       ├── logger.h                # Timestamped logging macros
│       ├── performance.h           # Performance timer
│       ├── mpp_decoder.h           # MPP hardware decoder wrapper
│       └── mpp_encoder.h           # MPP hardware encoder wrapper
│
├── models/                         # RKNN model files
└── third_party/                    # Third‑party libraries (symlinks)
```

---

## Quick Start

### Prerequisites

- **Hardware**: Rockchip RK3588 development board
- **Software**: Linux (aarch64), C++17 compiler, CMake 3.10+
- **Libraries**: RKNN, MPP, RGA, FFmpeg‑lite, OpenCV 4.x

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

Or set environment variables:

```bash
export RKNN_API_PATH=/path/to/rknn
export MPP_PATH=/path/to/mpp
export RGA_PATH=/path/to/rga
export FFMPEG_ROOT=/path/to/ffmpeg-lite
export OPENCV_ROOT=/path/to/opencv4-1
```

### 3. Place Model

```bash
cp /path/to/your_person_detect.rknn models/person_detect.rknn
```

### 4. Edit Configuration

```bash
# For 4× RTSP cameras:
#   Edit camera0_url through camera3_url in default.config
#
# For 4× MP4 files (offline testing):
#   Set camera{N}_mode = file and camera{N}_url = path/to/file.mp4
```

### 5. Build

```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

### 6. Run

```bash
./low_power_detection                          # uses default.config
./low_power_detection -c /path/to/my.config    # custom config
```

---

## Configuration

See [default.config](default.config) for all available options.

### Capture Modes

```ini
# RTSP camera
camera0_mode = camera
camera0_url = rtsp://admin:pass@192.168.1.101:554/stream

# Local MP4 file (offline test, playback)
camera1_mode = file
camera1_url = assets/videos/channel1.mp4
```

### Key Parameters

| Parameter | Default | Description |
|-----------|---------|-------------|
| `proximity_area_ratio` | 0.12 | BBox area > 12% → "close" |
| `alert_hold_time_ms` | 2000 | Ms without person before exiting ALERT (time‑based hysteresis) |
| `watch_frame_skip` | 10 | Infer every 10th frame in WATCH |
| `watch_frame_skip` | 10 | Infer every 10th frame in WATCH mode |
| `enable_rtmp` | true | Enable RTMP streaming after alert |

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
| `librga.so` | HW image processing | Rockchip SDK |
| `ffmpeg-lite` | Demux RTSP/RTMP | Rockchip SDK / self‑build |
| OpenCV 4.x | Image processing, VideoWriter | Rockchip SDK / self‑build |
| pthread, dl | Threading, dynamic load | System |

---

## Roadmap

- [x] Project skeleton & architecture design
- [x] Config singleton with `.config` parser
- [x] Thread‑safe utilities (FrameBuffer, MemoryPool, ThreadPool, Logger)
- [x] Header interfaces for all modules
- [x] Pipeline state machine (WATCH ↔ ALERT)
- [x] Dual capture mode (Camera + File)
- [ ] Capture module implementation (StreamLoader + FileReader)
- [ ] RKNN detector implementation
- [ ] Tracker & analysis module implementation
- [ ] Recorder module implementation
- [ ] Streaming module implementation
- [ ] End‑to‑end integration test
- [ ] Performance optimization (zero‑copy, RGA paths)

Detailed plan (Chinese): [todo.md](todo.md)

---

## License

This project is licensed under the MIT License. See [LICENSE](LICENSE) for details.

---

# Low Power Detection

> 中文 | [English](#low-power-detection)

低功耗智能检测系统 — 在低帧率值守模式下运行，当有人靠近时自动切换为高帧率录像并进行实时行为分析。人员离开后保存录像片段，恢复低帧率监控。

## 概述

**Low Power Detection** 是一个面向瑞芯微 **RK3588** 嵌入式平台的 C++ 智能监控管道。支持 4 路视频采集（RTSP 摄像头或本地 MP4 文件）、NPU 加速人体检测、自动告警录像 — 聚焦低功耗与模块化架构。

**状态机**：WATCH（低帧率值守，每 10 帧推理一次，检测到人立刻切 ALERT）↔ ALERT（全帧率录像 + 行为分析，无人 2 秒后退出），基于时间防抖，无冷却期。

## 项目结构

```
low_power_detection/
├── README.md
├── main.cpp                    # 程序入口
├── CMakeLists.txt              # CMake 构建配置
├── default.config              # 默认配置文件
├── todo.md                     # 实施路线图
└── src/                        # 源码 (按功能分目录)
    ├── config/                 # 配置模块 (单例, .config 解析)
    ├── capture/                # 采集模块 (camera + file 双模式)
    ├── inference/              # 推理模块 (RKNN NPU)
    ├── analysis/               # 分析模块 (靠近判断 + 行为分析)
    ├── recording/              # 录像模块 (MP4)
    ├── streaming/              # 推流模块 (RTMP)
    ├── pipeline/               # 管道调度 (WATCH/ALERT 状态机)
    └── utils/                  # 工具模块 (buffer, 日志, 线程池, ...)
```

## 关键特性

- **4 路独立采集**，支持 RTSP 摄像头和 MP4 文件两种模式
- **RKNN NPU 推理**，利用 RK3588 三核 NPU
- **MPP 硬件编解码**，H.264/H.265 低功耗
- **WATCH/ALERT 双模式**，WATCH→ALERT 立即切换，ALERT→WATCH 时间防抖 (2s)
- **模块解耦**：采集、推理、推流独立线程，通过 `FrameBuffer` 通信
- **文件配置**：`.config` 格式，无需重新编译

详细设计文档见 [todo.md](todo.md)。

## 构建

```bash
mkdir build && cd build
cmake ..
make -j$(nproc)
```

## 许可证

MIT License
