# `src/inference/` — 推理模块

NPU 检测推理 + 多目标跟踪 + 推理引擎编排。支持 **3 核 NPU 并行** 推理，通过 ThreadPool 将 4 路帧轮询分配到 3 个独立 NPU 核心。

## 文件

| 文件 | 说明 |
|------|------|
| [rknn_detector.h](rknn_detector.h) | RKNN NPU 检测器接口 — YOLOv8 推理 + RGA 预处理 |
| [rknn_detector.cpp](rknn_detector.cpp) | NPU 推理实现: RGA 预处理 → rknn_run → 后处理 (NMS) |
| [tracker.h](tracker.h) | IoU 多目标跟踪器接口 |
| [tracker.cpp](tracker.cpp) | 贪心 IoU 匹配 + 增删 track 管理 |
| [inference_engine.h](inference_engine.h) | 推理引擎 — 多 NPU 并行编排 + 检测→跟踪→分析 |
| [inference_engine.cpp](inference_engine.cpp) | Phase 1 并行检测 + Phase 2 串行后处理 |

## 多 NPU 并行架构

```
InferenceEngine (1 个主推理线程)
  │
  ├── RknnDetector × 3 (每个绑定独立 NPU 核心)
  │     ├── Core 0: rknn_set_core_mask(ctx, RKNN_NPU_CORE_0)
  │     ├── Core 1: rknn_set_core_mask(ctx, RKNN_NPU_CORE_1)
  │     └── Core 2: rknn_set_core_mask(ctx, RKNN_NPU_CORE_2)
  │     每个有独立的 rknn_context + mutex 保护
  │
  ├── dpool::ThreadPool(4) — 并行调度
  │     └── 4 路帧 → 轮询分配到 3 个 NPU 核心 (第 4 路排队等待)
  │
  └── Channel[0..3] (每路独立上下文)
        ├── Tracker           # IoU 多目标跟踪
        ├── ProximityMonitor  # 靠近判断 (analysis/)
        ├── BehaviorAnalyzer  # 行为分析 (analysis/)
        └── 画框 (640×640 BGR) → InferResult → Pipeline 回调
```

### 两阶段推理流程

```
inferLoop():
  Phase 1 (ThreadPool 并行):
    轮询 4 路 FrameBuffer → 获取 ChannelFrame
    for each valid frame:
      submit to ThreadPool:
        [RGA] imresize(any→640×640) + imcvtcolor(BGR→RGB)
        rknn_run on assigned NPU core (mutex-protected)
        NMS 后处理 → DetectResult
    等待所有 future 完成

  Phase 2 (主线程串行):
    for each channel:
      Tracker::update(det)           → vector<Track>
      ProximityMonitor::update()      → map<id, ProximityState>
      BehaviorAnalyzer::analyze()     → map<id, BehaviorResult>
      Draw boxes on 640×640 BGR
      callback(InferResult{...})      → 通知 Pipeline
```

```
Phase 1 (并行)                    Phase 2 (串行)
┌───────────────────────┐       ┌──────────────────────┐
│ ch0 → NPU Core 0 ────►│       │ ch0: track→prox→     │
│ ch1 → NPU Core 1 ────►│───●──►│   behavior→draw→cb   │
│ ch2 → NPU Core 2 ────►│       │ ch1: ...             │
│ ch3 → NPU Core 0 ────►│       │ ch2: ...             │
│ (round-robin + mutex) │       │ ch3: ...             │
└───────────────────────┘       └──────────────────────┘
```

每个 NPU 核心有独立的 `rknn_context` (独立 `rknn_init` + `rknn_set_core_mask`)，加载同一 `person_detect.rknn`模型。第 4 路轮询分配到首个可用核心，由互斥锁阻塞直到该核心空闲。

## RknnDetector 数据流

```
输入: cv::Mat BGR (任意分辨率, 如 1920×1080)
  │
  ├─ 预处理 ────────────────────────────────────
  │  [RGA] imresize(any → 640×640 BGR)
  │  [RGA] imcvtcolor(BGR → RGB)
  │  失败 → cv::resize + cv::cvtColor (CPU fallback)
  │
  ├─ NPU 推理 ──────────────────────────────────
  │  rknn_inputs_set(ctx, input_640x640_RGB)
  │  rknn_run(ctx)
  │  rknn_outputs_get(ctx) → int8 quantized tensor
  │
  └─ 后处理 ────────────────────────────────────
     反量化 int8 → float
     YOLOv8 输出解码: cxcywh → xyxy (640×640 像素空间)
     NMS (IoU=0.45)
     输出: DetectResult {boxes: [{x1,y1,x2,y2,conf,cls_id}]}
```

## Tracker

基于 IoU 的轻量多目标跟踪器：

```
每帧:
  1. 贪心 IoU 匹配 (阈值 0.3): 检测框 ↔ 已有 track
  2. 匹配成功 → 更新 track (age++, hits++)
  3. 未匹配检测 → 创建新 track (分配新 ID)
  4. 未匹配 track → age--, age≤0 时删除
  5. hits ≥ min_hits(3) 的 track 输出
```

无需外部依赖 (不依赖 ByteTrack/DeepSort)，适合最多 10 人的场景。

> 画框在 640×640 模型分辨率图像上进行（与参考工程 multhread_decode_infer_mulmodel 一致），
> 后续 Pipeline 中用 RGA 将 640×640 缩放为 640×540 tile 参与 2×2 合成。
