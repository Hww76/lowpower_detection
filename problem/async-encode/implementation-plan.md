# 异步编码改造 — 实施状态

> **状态**: ✅ 已实现并编译通过，板端运行验证中  
> **实施日期**: 2026-08-05  
> **方案**: 原 plan 文件内容保留于下方，此为实际实施完成后的状态记录

---

## 实施结果

### 改动文件清单

| 文件 | 改动内容 | 状态 |
|------|---------|------|
| `src/config/app_config.h` | 新增 `FrameDropPolicy` 枚举 + `recorder_frame_drop` 字段 | ✅ |
| `src/config/app_config.cpp` | 新增 `recorder_frame_drop` key 解析 | ✅ |
| `src/recording/recorder.h` | 新增 `encode_queue_` + `encode_thread_` + `drop_policy_` + `encodeLoop()` | ✅ |
| `src/recording/recorder.cpp` | `write()` 异步入队 + `encodeLoop()` 独立编码线程 + `stop()` 线程回收 | ✅ |
| `src/capture/local_camera_reader.cpp` | `push()` 失败 → 按 `recorder_frame_drop` 策略处理 | ✅ |
| `src/capture/file_reader.cpp` | 同上 | ✅ |
| `src/capture/stream_loader.cpp` | 原来 `push()` 未检查返回值 → 加上返回值检查 + 丢帧策略 | ✅ |

### 验证结果 (板端运行)

| 项目 | 结果 |
|------|------|
| 编译 | ✅ 通过 (`[100%] Built target low_power_detection`) |
| `push 超时` 日志刷屏 | ✅ 已消除，不再频繁出现 |
| 编码线程生命周期 | ✅ `start()` 创建 → `stop()` 正常 join，多次 ALERT 无泄漏 |
| 录像文件生成 | ✅ MP4 正常保存，可播放 |

### 已知问题

~~丢帧现象导致画面"倍速"感~~。

**原因分析**: ALERT 模式 `onInferResult()` 对每路通道各调一次 `composeGrid() + write()`，相当于每推理周期入队 4 帧，但编码线程固定 25fps 输出。队列中短期内会积压，积压被消费时录像中帧的时间戳跨度被压缩，画面表现加速。

**实际表现**: 丢帧现象存在，但比之前同步阻塞导致的大面积丢帧好很多。后续可通过以下优化：
- Pipeline 端去重：每个推理周期 `composeGrid()` 只做一次
- 或增大编码队列 + 降低入队频率

---

## 架构变更

### 改造前 (同步阻塞)

```
推理线程 (inferLoop)
  → Pipeline::onInferResult()
    → composeGrid()
    → recorder_->write(frame)  ←── MPP 编码阻塞 0~50ms，推理线程卡住
      → encodeFrame() → poll encode_get_packet (50ms)
      → av_interleaved_write_frame()
```

### 改造后 (异步)

```
推理线程 (inferLoop)                         编码线程 (encodeLoop, 独立)
  → Pipeline::onInferResult()                   → waitAndPop 编码队列
    → composeGrid()                               → encodeFrame()  ← 阻塞安全
    → recorder_->write(frame)                     → av_interleaved_write_frame()
      → encode_queue_->push(frame, 10ms)
        (非阻塞入队)

采集线程 (capture)                            
  → FrameBuffer<ChannelFrame>::push(frame)
    失败 → 按 recoreder_frame_drop 策略:
      DROP_OLDEST → tryPop 弹旧 + retry push
      DROP_NEWEST → 丢弃当前帧 + log warning
```

### 丢帧策略统一入口

```
recorder_frame_drop (config)
    ├── Recorder::write()        → encode_queue_ (编码队列 cv::Mat, 容量 30)
    ├── LocalCameraReader        → FrameBuffer<ChannelFrame> (每路 fpx 帧)
    ├── FileReader               → FrameBuffer<ChannelFrame>
    └── StreamLoader             → FrameBuffer<ChannelFrame>
```

策略：
- `drop_oldest`（默认）: 弹队首旧帧，入队尾新帧 → 录像时间连续
- `drop_newest`: 直接丢弃当前帧 → 录像可能跳帧

---

## 后续优化方向

1. **Pipeline composeGrid 去重**: 当前每路 `onInferResult` 都调一次 composeGrid，实际只需每推理周期调一次
2. **编码队列容量调优**: 根据实际 MPP 编码吞吐量动态调整
3. **采集 FrameBuffer 丢帧统计**: 接入性能监控，暴露丢帧率指标

---

以下是原始实施计划（归档）：

---

# 异步编码改造方案（原计划）

## Context

问题 B：ALERT 状态下，`Pipeline::onInferResult()` 同步调用 `recorder_->write()`，MPP 硬件编码的 `encode_get_packet` 轮询（最多 50ms）阻塞了推理线程，导致推理线程无法回到 `inferLoop()` 顶部消费 FrameBuffer，采集线程 push 超时丢帧。

**目标**：在 Pipeline 和 Recorder 之间插入编码队列 + 独立编码线程，推理线程只负责入队（非阻塞），编码线程负责阻塞式 MPP 编码 + FFmpeg mux。

## 设计

参照 `StreamPusher` 的线程模型：

```
StreamPusher:
  FrameBuffer<StreamTask> → pushTask() 入队 → pushLoop() 独立线程消费

Recorder (新):
  FrameBuffer<cv::Mat> → write() 入队 → encodeLoop() 独立线程消费
```

### 改造后的数据流

```
推理线程 (inferLoop)
  → Pipeline::onInferResult()
    → composeGrid()             # RGA 2×2 合成
    → recorder_->write(frame)   # 非阻塞 push 到编码队列 [新]
         │
         ▼
编码线程 (encodeLoop, 独立)    [新]
  → waitAndPop 编码队列
  → MppEncoder::encodeFrame()   # BGR → RGA YUV → MPP 编码 (阻塞 OK)
  → av_interleaved_write_frame() # FFmpeg MP4 mux
```

## 实施记录

### 文件改动

| 文件 | 改动内容 |
|------|---------|
| `src/config/app_config.h` | 新增 `recorder_frame_drop` 配置字段 + 策略枚举 |
| `src/config/app_config.cpp` | 新增 `"recorder_frame_drop"` 解析 |
| `src/recording/recorder.h` | 新增编码队列 + 编码线程 + 策略成员 |
| `src/recording/recorder.cpp` | 异步编码实现 |
| `src/capture/local_camera_reader.cpp` | push 失败按丢帧策略处理 |
| `src/capture/file_reader.cpp` | 同上 |
| `src/capture/stream_loader.cpp` | 原 push 未检查返回值，加上返回值检查 + 丢帧策略 |

Pipeline 和 InferenceEngine 不改。

### 1. app_config.h / app_config.cpp — 新增丢帧策略配置

**枚举**（`app_config.h`，`CaptureMode` 枚举旁）：

```cpp
/// 编码队列满时的丢帧策略
enum class FrameDropPolicy {
    DROP_OLDEST,   // 丢弃队列中最旧的帧（保留最新）
    DROP_NEWEST,   // 丢弃当前新帧（保留旧帧）
};
```

**配置字段**（`AppConfig` 类中，录像配置区域）：

```cpp
FrameDropPolicy recorder_frame_drop = FrameDropPolicy::DROP_OLDEST;
```

**配置文件用法**（`default.config`）：

```ini
# 编码队列满时丢帧策略: drop_oldest(默认) | drop_newest
recorder_frame_drop = drop_oldest
```

### 2. recorder.h — 接口改造

**新增私有成员**:
```cpp
std::unique_ptr<FrameBuffer<cv::Mat>> encode_queue_;
std::thread encode_thread_;
std::atomic<bool> encode_running_{false};
FrameDropPolicy drop_policy_ = FrameDropPolicy::DROP_OLDEST;  // 从 config 读取
```

### 3. recorder.cpp — 实现改造

#### `write()` — 异步入队 + 丢帧策略

```cpp
cv::Mat frame_copy = composite_frame.clone();

if (!encode_queue_->push(frame_copy, 10)) {
    if (drop_policy_ == FrameDropPolicy::DROP_OLDEST) {
        cv::Mat old;
        encode_queue_->tryPop(old);  // 弹掉最旧帧腾空间
        if (!encode_queue_->push(frame_copy, 10)) {
            LOG_WARN("[Recorder] 编码队列满，丢弃当前帧");
        }
    } else {
        LOG_WARN("[Recorder] 编码队列满，丢弃当前帧");
    }
}
```

#### `encodeLoop()` — 独立编码线程

```cpp
void Recorder::encodeLoop() {
    cv::Mat frame;
    while (encode_queue_->waitAndPop(frame)) {  // shutdown + empty → false
        if (frame.empty() || !encoder_) continue;
        
        uint8_t pkt_buf[1024 * 1024];
        int pkt_size = sizeof(pkt_buf);
        int ret = encoder_->encodeFrame(frame.data, w, h, pkt_buf, &pkt_size);
        
        if (ret == 0 && pkt_size > 0) {
            AVPacket pkt;
            av_init_packet(&pkt);
            pkt.data = pkt_buf;
            pkt.size = pkt_size;
            pkt.stream_index = video_stream_->index;
            pkt.pts = frame_index_ * (1000 / config_.output_fps);
            pkt.dts = pkt.pts;
            pkt.duration = 1000 / config_.output_fps;
            av_packet_rescale_ts(&pkt, {1, 1000}, video_stream_->time_base);
            av_interleaved_write_frame(fmt_ctx_, &pkt);
            frame_index_++;
        }
    }
}
```

#### `stop()` — 优雅关闭

```cpp
std::string Recorder::stop() {
    if (!is_recording_) return "";
    
    // 1. 关闭编码队列 → 唤醒编码线程
    if (encode_queue_) encode_queue_->shutdown();
    // 2. 等待编码线程处理完剩余帧后退出
    if (encode_thread_.joinable()) encode_thread_.join();
    // 3. 释放 MPP 编码器 (flush)
    encoder_.reset();
    // 4. 关闭 FFmpeg muxer
    if (fmt_ctx_) {
        av_write_trailer(fmt_ctx_);
        if (!(fmt_ctx_->oformat->flags & AVFMT_NOFILE))
            avio_closep(&fmt_ctx_->pb);
        avformat_free_context(fmt_ctx_);
        fmt_ctx_ = nullptr;
    }
    
    is_recording_ = false;
    return output_path_;
}
```

### 4. capture readers — 丢帧策略统一

三个采集读取器的 FrameBuffer push 统一加入丢帧策略：

```cpp
// local_camera_reader / file_reader / stream_loader 统一模式：
if (!output_buffer_->push(cf, timeout)) {
    auto policy = AppConfig::getInstance().recorder_frame_drop;
    if (policy == FrameDropPolicy::DROP_OLDEST) {
        ChannelFrame old;
        output_buffer_->tryPop(old);
        if (!output_buffer_->push(cf, timeout)) {
            LOG_WARN("[Reader] ch%d push 超时 (已尝试 drop_oldest)", channel_id);
        }
    } else {
        LOG_WARN("[Reader] ch%d push 超时", channel_id);
    }
}
```

### 线程安全说明

- `MppEncoder::encodeFrame()` 中使用了 `static thread_local DmaBuffer`，每个线程独立，安全
- `MppEncoder::encodeYuv()` 中访问 `ctx_`, `mpi_`, `frm_grp_` 等成员，只有编码线程访问，安全
- `frame_index_` 只有编码线程写入，`start()` 重置为 0，无竞争
- `fmt_ctx_`, `video_stream_` 只有编码线程使用，`stop()` 在 join 之后才释放，安全
- `is_recording_` 在 `start()/stop()` 中设置，Pipeline 在回调中只读，原子性由创建/销毁顺序保证

### 队列容量选择

- 编码队列容量 = 30 帧 ≈ 1.2 秒缓冲（按 25fps 输出）
- 采集 FrameBuffer 容量 = `cam_cfg.fps`（默认 25，见问题 C）
