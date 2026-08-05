# `src/pipeline/` — 管道模块

全局 WATCH/ALERT 状态机 + RGA 2×2 合成，是整个系统的调度中心。
ALERT 支持双触发源：人体靠近 (NPU) **或** 车身晃动 (陀螺仪)，两者通过 OR 逻辑联动。

## 文件

| 文件 | 说明 |
|------|------|
| [pipeline.h](pipeline.h) | 管道接口 — 全局状态机 + composeGrid 声明 |
| [pipeline.cpp](pipeline.cpp) | 管道实现 — 状态转换 + RGA 合成 |

## 状态机

```
          ┌──────────────────────────────────────────┐
          │               WATCH                       │
          │  - 低帧率扫描 (每10帧推理1次)              │
          │  - 更新 latest_frames_[4]                  │
          │  - 检查: 任意通道 is_close?                  │
          │  - 检查: gyro_reader_->isShaking()?         │
          └────────────┬─────────────────────────────┘
                       │ person_close OR shaking → enterAlert()
                       ▼
          ┌──────────────────────────────────────────┐
          │               ALERT                       │
          │  - 每帧处理 (高帧率)                       │
          │  - composeGrid() → 1280×1080               │
          │  - Recorder::write(composite)              │
          │  - 检查: 全部通道无 close AND 无晃动 > 2s?  │
          └────────────┬─────────────────────────────┘
                       │ shouldExitAlert() → exitAlert()
                       ▼
          ┌──────────────────────────────────────────┐
          │  退出 ALERT                                │
          │  - Recorder::stop() → MP4 路径             │
          │  - StreamPusher::pushTask(path)            │
          │  - FileSender::sendFile(path)              │
          │  - → WATCH                                 │
          └──────────────────────────────────────────┘
```

**全局 ALERT 策略**: 任意通道有人靠近 **或** 陀螺仪检测到晃动 → 立即 ALERT。
全部通道无人靠近 **且** 晃动停止，持续超过 `alert_hold_time_ms` 才退出 WATCH。
无冷却期 (WATCH→ALERT 零延迟)，2 秒防抖 (ALERT→WATCH)。

### ALERT 触发源

| 触发源 | 来源 | 机制 |
|--------|------|------|
| 人体靠近 | InferenceEngine 回调 `InferResult` | `result.alert_triggered` (任意通道 bbox 面积 > 阈值) |
| 车身晃动 | GyroReader 轮询 | `gyro_reader_->isShaking()` (原子变量, lock-free) |

> 两个触发源可同时或独立触发。只有两者都消失且超过 `alert_hold_time_ms` 才退出 ALERT。

## 2×2 合成 (composeGrid)

```
输入: latest_frames_[0..3]  (640×640 BGR, 带检测框)
  │
  ├── 通道 0: [RGA] imresize(640×640 → 640×540) → tile @ (0, 0)
  ├── 通道 1: [RGA] imresize(640×640 → 640×540) → tile @ (640, 0)
  ├── 通道 2: [RGA] imresize(640×640 → 640×540) → tile @ (0, 540)
  ├── 通道 3: [RGA] imresize(640×640 → 640×540) → tile @ (640, 540)
  │
  └── 缺失通道 → 黑色 640×640 tile → 缩放至 640×540
  │
输出: 1280×1080 BGR 合成图
```

```
    640        640
  ┌───────┬───────┐
  │       │       │
  │ ch0   │ ch1   │ 540
  │       │       │
  ├───────┼───────┤
  │       │       │
  │ ch2   │ ch3   │ 540
  │       │       │
  └───────┴───────┘
```

**RGA 优先 + CPU fallback**: 每路先尝试 RGA `imresize`，失败则使用 `cv::resize` + `cv::copyTo`。

## 初始化流程

```cpp
Pipeline::initialize(config)
  ├── CaptureManager::initialize()          # 创建 4 路采集器
  ├── InferenceEngine::initialize()         # 加载 RKNN 模型 (3 核各一份)
  │     └── setResultCallback(onInferResult)  # 注册回调
  ├── GyroReader::initialize(config)        # 扫描/校准/启停陀螺仪 (可选)
  ├── Recorder::initialize()               # 创建 clips/ 目录
  ├── StreamPusher::initialize()           # 读取 RTMP URL
  └── FileSender::initialize(config)       # 读取 TCP 端口 (可选)
```

## 回调驱动的运行模型

Pipeline 不持有独立主循环线程。推理结果由 `InferenceEngine` 通过回调推送：

```
InferenceEngine::inferLoop() (独立线程)
  │  处理帧 → InferResult
  └→ Pipeline::onInferResult(result)
       ├── 更新 latest_frames_[ch]
       ├── WATCH: 检查 any_close OR isShaking → enterAlert()
       └── ALERT: composeGrid() → Recorder::write()
                  → 检查 shouldExitAlert() → exitAlert()
                        ├── StreamPusher::pushTask(mp4_path)
                        └── FileSender::sendFile(mp4_path)
```

## 统计

```cpp
pipeline.printStats();
// ========== Pipeline 统计 ==========
//   Channel count: 4
//   Alert count: 3
//   State: WATCH
//   Gyro enabled: yes
// ====================================
```
