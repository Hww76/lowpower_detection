# `src/inference/` — 推理模块

NPU 检测推理 + 多目标跟踪 + 推理引擎编排。

## 文件

| 文件 | 说明 |
|------|------|
| [rknn_detector.h](rknn_detector.h) | RKNN NPU 检测器接口 — YOLOv8 推理 + RGA 预处理 |
| [rknn_detector.cpp](rknn_detector.cpp) | NPU 推理实现: RGA 预处理 → rknn_run → 后处理 (NMS) |
| [tracker.h](tracker.h) | IoU 多目标跟踪器接口 |
| [tracker.cpp](tracker.cpp) | 贪心 IoU 匹配 + 增删 track 管理 |
| [inference_engine.h](inference_engine.h) | 推理引擎 — 编排检测→跟踪→分析 |
| [inference_engine.cpp](inference_engine.cpp) | 轮询 4 路 FrameBuffer + 逐帧处理 |

## 架构

```
InferenceEngine (1 个推理线程)
  │
  ├── RknnDetector (全局共享 1 个 NPU 模型)
  │     ├── RGA imresize(any→640×640)
  │     ├── RGA imcvtcolor(BGR→RGB)
  │     ├── rknn_inputs_set → rknn_run → rknn_outputs_get
  │     └── 后处理: NMS + 坐标映射 (归一化→640×640 像素)
  │
  └── Channel[0..3] (每路独立上下文)
        ├── Tracker           # IoU 多目标跟踪
        ├── ProximityMonitor  # 靠近判断 (analysis/)
        ├── BehaviorAnalyzer  # 行为分析 (analysis/)
        └── 画框 (640×640 BGR) → InferResult → Pipeline 回调
```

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

## InferenceEngine 主循环

```cpp
while (!stop) {
    for (int ch = 0; ch < 4; ++ch) {
        ChannelFrame cf;
        if (!capture->tryGetFrame(ch, cf)) continue;

        // 单帧处理流水线:
        DetectResult det = detector_->infer(cf.frame);       // ① NPU 推理
        vector<Track> tracks = tracker[ch]->update(det);     // ② 跟踪
        auto proximity = proximity[ch]->update(tracks);      // ③ 靠近判断
        auto behaviors = behavior[ch]->analyze(...);         // ④ 行为分析
        cv::Mat annotated = drawBoxes(640×640, tracks);     // ⑤ 画框
        callback(InferResult{annotated, tracks, ...});       // ⑥ 通知 Pipeline
    }
}
```

> 画框在 640×640 模型分辨率图像上进行（与参考工程 multhread_decode_infer_mulmodel 一致），
> 后续 Pipeline 中用 RGA 将 640×640 缩放为 640×540 tile 参与 2×2 合成。
