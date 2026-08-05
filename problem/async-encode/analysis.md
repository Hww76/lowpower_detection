# 问题 B：ALERT 状态下 MPP 编码阻塞推理线程导致 FrameBuffer push 超时

> **状态**: 待修复  
> **发现日期**: 2026-08-04  
> **影响范围**: Pipeline、Recorder、InferenceEngine、Capture  
> **严重程度**: 高 — ALERT 模式下持续丢帧，录像可能卡顿

---

## 1. 现象（来自 todo.md）

进入 ALERT 后约 **400ms** 即出现 `[LocalCameraReader] ch0 push 超时`，持续刷屏。

```
+0ms    进入 ALERT, recorder_->start() 初始化 MPP + FFmpeg
+9ms    MPP 初始化完成
+437ms  第 1 次 push 超时 (buffer 已满, 等了 100ms 无人取)
+500ms  第 2 次 push 超时
...持续每 100-500ms 一次
```

## 2. 根因：推理线程身兼"消费者"和"编码者"两职

推理线程（`InferenceEngine::inferLoop`）同时承担了**消费 FrameBuffer** 和**同步执行 MPP 编码**两个角色。编码阻塞导致消费中断，形成生产者-消费者的死锁链条。

### 2.1 阻塞链全景

```
┌─────────────────────────────────────────────────────────────────────┐
│                        采集线程 (每路独立)                            │
│                                                                      │
│  LocalCameraReader::runLoop()                                        │
│    → V4L2 dequeue                                                   │
│    → RGA YUV→BGR                                                    │
│    → output_buffer_->push(cf, 100ms)   ←── 第 3 环：等待 100ms 超时  │
│         │                                    buffer 满，无人消费       │
└─────────┼───────────────────────────────────────────────────────────┘
          │
          ▼
┌─────────────────────────────────────────────────────────────────────┐
│                      FrameBuffer (有界队列)                           │
│                                                                      │
│  容量: cam_cfg.fps (默认 25)                                         │
│  状态: 满 (采集线程 push 不进去)                                       │
│                                                                      │
│  ← 本该由推理线程 tryGetFrame() 消费，但它被阻塞了...                   │
└─────────────────────────────────────────────────────────────────────┘
          │
          │ (推理线程本该在这里 tryGetFrame，但它卡在下面)
          ▼
┌─────────────────────────────────────────────────────────────────────┐
│                    推理线程 (唯一消费者)                               │
│                                                                      │
│  InferenceEngine::inferLoop()                                        │
│    Phase 1: tryGetFrame() [OK] → ThreadPool 提交 NPU 推理             │
│    Phase 2: future.get() → processResult()                           │
│      → result_cb_(result)           ←── 第 2 环：回调中同步阻塞！      │
│           │                                                            │
│           ▼                                                            │
│  Pipeline::onInferResult()  [ALERT 状态]                              │
│    → composeGrid()             RGA 2×2 合成 (~1ms)                    │
│    → recorder_->write(frame)   ←── 第 1 环：同步 MPP 编码阻塞          │
│         │                                                            │
│         ▼                                                            │
│  Recorder::write()                                                   │
│    → MppEncoder::encodeFrame()                                       │
│      → RGA BGR→YUV420P (DMA)                                        │
│      → encode_put_frame()                                            │
│      → poll encode_get_packet()  ←── 阻塞点 (最多 50ms)               │
└─────────────────────────────────────────────────────────────────────┘
```

### 2.2 代码调用链追踪

**Step 1** — 回调入口：[inference_engine.cpp:157](source_code/inference_engine.cpp#L157)

```cpp
// Phase 2: 收集结果，串行执行每路后处理
for (auto& task : tasks) {
    DetectResult det = task.future.get();  // 等待 NPU 推理结果
    // ...
    InferResult result = processResult(cframe, det);
    if (result_cb_) result_cb_(result);   // → 进入 Pipeline::onInferResult()
}
```

**Step 2** — Pipeline ALERT 处理：[pipeline.cpp:190-194](source_code/pipeline.cpp#L190-L194)

```cpp
// ALERT 模式
// 合成并录制
cv::Mat composite = composeGrid();
if (!composite.empty() && recorder_->isRecording()) {
    recorder_->write(composite);   // 同步调用，阻塞推理线程！
}
```

**Step 3** — Recorder 编码：[recorder.cpp:160](source_code/recorder.cpp#L160)

```cpp
void Recorder::write(const cv::Mat& composite_frame) {
    // ...
    int ret = encoder_->encodeFrame(frame_to_encode.data, w, h,
                                     pkt_buf, &pkt_size);
    // ...
}
```

**Step 4** — MPP 编码阻塞点：[mpp_encoder.cpp:372-384](source_code/mpp_encoder.cpp#L372-L384)

```cpp
// 轮询获取编码输出 (最多等 50ms)
const int max_retries = 50;
for (int r = 0; r < max_retries; r++) {
    ret = mpi_->encode_get_packet(ctx_, &packet);
    if (ret == MPP_OK && packet) break;
    if (ret != MPP_ERR_TIMEOUT) {
        // 非超时错误，直接返回
        *packet_size = 0;
        // ...
        return 0;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));  // 每次等 1ms
}
```

**Step 5** — 采集线程超时：[local_camera_reader.cpp:125](source_code/local_camera_reader.cpp#L125)

```cpp
if (!output_buffer_->push(std::move(cf), 100)) {   // 100ms 超时
    LOG_WARN("[LocalCameraReader] ch%d push 超时", channel_id_);
}
```

### 2.3 阻塞时间估算

ALERT 模式下，`onInferResult()` 对每路通道各调用一次，每帧都执行 `recorder_->write()`：

| 操作 | 耗时 | 说明 |
|------|------|------|
| `composeGrid()` | ~1-5ms | RGA 4 路 640×640→540 tile 缩放 + 拼接 |
| `MppEncoder::encodeFrame()` RGA BGR→YUV | ~1-3ms | DMA 硬件颜色转换 |
| `encode_put_frame()` | ~0.5ms | 送入 MPP 编码队列 |
| `encode_get_packet()` poll | **0~50ms** | 轮询等待 H.264 输出包 |
| **单帧总计** | **~3~58ms** | 取决于 MPP 编码器响应速度 |

Phase 2 按通道串行处理：若 4 路都有帧，则 4 路×50ms = 最多 200ms 阻塞。

此时采集线程以 25fps 产帧（每 40ms 一帧），4 路同时产帧，FrameBuffer 容量 25 帧，不到半秒即满。

## 3. 触发条件

1. 系统进入 ALERT 状态
2. `recorder_->write()` 每帧同步调用 MPP 编码
3. MPP 编码轮询 `encode_get_packet` 在推理线程上下文中阻塞
4. 推理线程无法回到 `inferLoop()` 顶部调用 `tryGetFrame()` 消费 FrameBuffer
5. 采集线程持续产帧，FrameBuffer 迅速填满（~400ms 内 4 路共 ~40 帧 > 容量 25）

## 4. 影响

- ALERT 模式下**持续丢帧**（采集线程 push 超时，帧被丢弃）
- 2×2 合成录像的帧率远低于目标 25fps，画面不流畅
- 日志刷屏 `push 超时`，掩盖其他关键信息
- 采集线程的 dequeue/requeue 间隔被拉长，V4L2 驱动层可能积压

## 5. 修复方向

### 方案 A：异步编码 (推荐)

在 Pipeline 和 Recorder 之间插入一个编码队列 + 独立编码线程：

```
InferenceEngine → callback → Pipeline
                               ├── composeGrid()
                               └── 编码队列.push(composite)  ← 非阻塞
                                      │
                                      ▼
                              编码线程 (独立):
                                while (编码队列.pop(frame)) {
                                    recorder_->write(frame);  // 阻塞在这里，不影响推理
                                }
```

**优点**: 彻底解耦，推理线程不受编码速度影响  
**改动范围**: [pipeline.cpp](source_code/pipeline.cpp)、[recorder.cpp](source_code/recorder.cpp)

### 方案 B：增大 FrameBuffer

将 `frame_buffer_size` 配置项真正生效（当前用了 `fps` 而非 `config.frame_buffer_size`，见问题 C）。

**优点**: 改动极小  
**缺点**: 只延缓问题，不根治；buffer 再大也会满，只是时间问题

### 方案 C：减少 MPP 编码轮询次数

降低 `encode_get_packet` 的 `max_retries`，减少单帧编码阻塞时间。

**优点**: 改动极小  
**缺点**: 可能因编码器来不及输出而丢包（返回空 packet），录像出现坏帧

## 6. 相关文件清单

| 文件 | 角色 | 备份位置 |
|------|------|---------|
| `src/pipeline/pipeline.cpp` | ALERT 状态同步调用 `recorder_->write()` | [source_code/pipeline.cpp](source_code/pipeline.cpp) |
| `src/pipeline/pipeline.h` | Pipeline 接口定义 | [source_code/pipeline.h](source_code/pipeline.h) |
| `src/recording/recorder.cpp` | `write()` 方法调 MPP 编码 | [source_code/recorder.cpp](source_code/recorder.cpp) |
| `src/recording/recorder.h` | Recorder 接口定义 | [source_code/recorder.h](source_code/recorder.h) |
| `src/utils/mpp_encoder.cpp` | `encode_get_packet` 轮询阻塞点 | [source_code/mpp_encoder.cpp](source_code/mpp_encoder.cpp) |
| `src/utils/mpp_encoder.h` | MppEncoder 接口定义 | [source_code/mpp_encoder.h](source_code/mpp_encoder.h) |
| `src/inference/inference_engine.cpp` | `inferLoop` 回调触发阻塞 | [source_code/inference_engine.cpp](source_code/inference_engine.cpp) |
| `src/inference/inference_engine.h` | InferenceEngine 接口定义 | [source_code/inference_engine.h](source_code/inference_engine.h) |
| `src/capture/local_camera_reader.cpp` | 采集线程 push 100ms 超时 | [source_code/local_camera_reader.cpp](source_code/local_camera_reader.cpp) |
| `src/capture/capture_manager.cpp` | FrameBuffer 容量创建 | [source_code/capture_manager.cpp](source_code/capture_manager.cpp) |
| `src/capture/capture_manager.h` | CaptureManager 接口定义 | [source_code/capture_manager.h](source_code/capture_manager.h) |
| `src/utils/frame_buffer.h` | FrameBuffer push 超时机制 | [source_code/frame_buffer.h](source_code/frame_buffer.h) |

## 7. 关联问题

- **问题 C** ([todo.md](../../todo.md#L641-L651)): `frame_buffer_size` 配置无效 — 当前用 `fps` 替代 `config.frame_buffer_size` 作为 FrameBuffer 容量，buffer 实际更大（25 vs 期望的 4），但问题 B 仍会发生，说明即便 25 帧缓冲也不够。这也从侧面印证了异步编码的必要性。

## 8. 对话分析记录

### 用户推断

> "推理线程被视频编码阻塞了，recorder_->write()时，推理线程在这阻塞等待直到完成。而采集线程采集的帧想push到framebuffer，但是buffer满了，也是因为推理线程被阻塞而无法去帧。"

### Claude 验证结论

用户推断**完全正确**。详细验证过程见第 2 节阻塞链分析。

关键确认：

1. **`recorder_->write()` 在推理线程上下文中同步执行** — 通过回调链 `inferLoop → result_cb_ → onInferResult → recorder_->write()` 确认
2. **MPP 编码确实会阻塞** — `encode_get_packet` 最多轮询 50 次 × 1ms 等待硬件输出
3. **推理线程被阻塞期间无法消费 FrameBuffer** — `tryGetFrame()` 在 `inferLoop()` 顶部，控制流被阻塞在下方的回调中
4. **采集线程超时机制确实存在** — `push(cf, 100)` 等待 100ms 后返回 false 并打印 "push 超时"

### 代码关键行号

| 调用点 | 文件:行号 | 说明 |
|--------|----------|------|
| 回调触发 | [inference_engine.cpp:157](source_code/inference_engine.cpp#L157) | `result_cb_(result)` 进入 Pipeline |
| 同步写入 | [pipeline.cpp:193](source_code/pipeline.cpp#L193) | `recorder_->write(composite)` 阻塞推理线程 |
| 编码调用 | [recorder.cpp:160](source_code/recorder.cpp#L160) | `encoder_->encodeFrame(...)` |
| 阻塞轮询 | [mpp_encoder.cpp:372-384](source_code/mpp_encoder.cpp#L372-L384) | `encode_get_packet` poll 最多 50ms |
| 采集超时 | [local_camera_reader.cpp:125](source_code/local_camera_reader.cpp#L125) | `push(cf, 100)` 100ms 超时 |
| Buffer 容量 | [capture_manager.cpp:45](source_code/capture_manager.cpp#L45) | `buf_size = fps` (问题 C) |
