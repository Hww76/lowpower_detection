# 性能检测 & 跳帧处理 — 完整记录

> 整理自多轮对话，涵盖性能统计系统的设计实现、WATCH/ALERT 跳帧策略演进、以及过程中暴露的问题与修复。

---

## 一、需求

参考 `~/project/mulcamera_capture` 的性能检测，需要知道：

| 模块 | 指标 |
|------|------|
| 采集 | 采集一帧到推入 FrameBuffer 的平均耗时 |
| 推理 | WATCH 状态和 ALERT 状态每秒处理帧数（跳帧也算处理） |
| 推理 | 推理阶段平均耗时 |
| 录制 | record 收到帧到封装 MP4 的平均耗时 |

程序退出后将统计结果保存到 `log/YYYY-MM-DD.log`。

---

## 二、实现

### 2.1 StatsCollector 单例

[`utils/performance.h`](../../src/utils/performance.h) — 线程安全单例，提供：

```cpp
// 采集延迟
void recordCaptureLatency(int channel, double ms);

// 推理延迟
void recordInferenceLatency(double ms);

// FPS 计数 (跳帧也算)
void tickWatchFrame();
void tickAlertFrame();

// 状态时长追踪 (FPS 按时长分别计算)
void enterWatch();
void enterAlert();

// 丢帧统计
void recordDroppedFrame();

// 录制延迟
void recordRecordLatency(double ms);

// 输出
void printStats();                          // stderr
void saveToFile(const std::string& path);   // log/YYYY-MM-DD.log
```

输出格式：avg / P50 / P95 / P99 / min / max 分位数。

### 2.2 RAII 计时器 — ScopedTimer

```cpp
ScopedTimer timer([](double ms) {
    StatsCollector::instance().recordCaptureLatency(0, ms);
});
// ... 被计时的代码 ...
// 析构时自动调用回调
```

### 2.3 各模块埋点

**采集模块**：

| 文件 | 计时范围 |
|------|---------|
| `stream_loader.cpp:decoderCallback` | MPP 解码回调: YUV→BGR + 推入 FrameBuffer |
| `file_reader.cpp:runLoop` | `cap_.read()` → `output_buffer_->push()` |
| `local_camera_reader.cpp:runLoop` | V4L2 `dequeue` → `output_buffer_->push()` |

**推理模块** — `inference_engine.cpp:inferLoop`：
- 每轮循环计时，总耗时 / 帧数 = 平均每帧推理延迟
- `tickWatchFrame()` / `tickAlertFrame()` 在每帧消费时调用

**录制模块** — `recorder.h` / `recorder.cpp`：
- 新增 `EncodeTask` 结构体携带 `receive_time`
- `write()` 记录接收时间 → `encodeLoop()` MP4 mux 完成后计算完整延迟

**丢帧统计**：
- `stream_loader.cpp` / `file_reader.cpp` / `local_camera_reader.cpp`：FrameBuffer push 失败或 tryPop 挤掉旧帧时调用 `recordDroppedFrame()`

### 2.4 退出保存

[`main.cpp`](../../src/main.cpp)：程序退出时生成 `log/YYYY-MM-DD.log`。

### 2.5 输出示例

```
── 采集模块 (Capture → FrameBuffer) ──
  采样数 : 1023 帧
  平均   : 61.61 ms
  P50    : 91.75 ms
  P95    : 103.90 ms
  P99    : 105.22 ms

── 推理模块 (NPU 推理 + 后处理) ──
  采样数 : 527 帧
  平均   : 119.43 ms

── 推理吞吐 (FPS) ──
  WATCH 时长 : 45.2 秒, 251 帧, 5.55 fps (含跳帧)
  ALERT 时长 : 18.3 秒, 276 帧, 15.08 fps
  总运行时间 : 63.5 秒, 总计 527 帧, 8.30 fps

── 丢帧统计 (FrameBuffer 溢出) ──
  丢弃帧数 : 45
  采集总量 : 1068, 丢弃率 : 4.2%

── 录制模块 (收到帧 → MP4 封装) ──
  采样数 : 276 帧
  平均   : 16.83 ms
```

这是最开始alert不做跳帧时的数据
![alt text](63c5c035113ccdb5e84426474bbcb9c9.png)


---

## 三、跳帧策略演进

### 3.1 原始需求

> "alert状态也可以跳帧识别，当处于alert状态时的每一帧都需要记录保存到MP4，但是可以每5帧识别一次，增加配置参数"

> "watch状态的跳帧也放在推理引擎里"

核心约束：
- WATCH：每帧从 buffer 取出消费，只有 1/N 帧做 NPU 推理，其余丢弃（不推理不回调）
- ALERT：每帧从 buffer 取出消费，只有 1/N 帧做 NPU 推理，但**每帧都回调** Pipeline（复用上次检测框），确保 compose+record 不丢帧

### 3.2 初始实现问题

**问题 1**：WATCH 跳帧在 pipeline 的 `onInferResult` 里用 `return` 跳过，但推理引擎已经白白做了完整 NPU 推理。

```
旧流程: tryGetFrame → NPU推理(浪费!) → 后处理 → onInferResult → if(跳帧) return;
```

**问题 2**：跳帧统一用 `alert_frame_skip`，不支持 WATCH/ALERT 独立跳帧。

### 3.3 下沉到推理引擎

[`inference_engine.h`](../../src/inference/inference_engine.h) / [`inference_engine.cpp`](../../src/inference/inference_engine.cpp)：

- 新增 `alert_mode_` 原子变量 + `setAlertMode(bool)` 公开方法
- Pipeline 在 `enterAlert()`/`exitAlert()` 时调用 `inference_->setAlertMode(true/false)`

```cpp
void InferenceEngine::setAlertMode(bool alert) {
    bool was_alert = alert_mode_.exchange(alert);
    if (was_alert != alert) {
        // 模式切换时清除缓存，强制下一帧做完整 NPU 推理
        for (auto& ctx : channel_ctxs_) {
            ctx.has_cached_result = false;
            ctx.frame_count = 0;
        }
    }
}
```

**模式感知的 inferLoop**：

```
WATCH: tryGetFrame每帧 → tickWatchFrame
       ├─ 帧%watch_skip≠0: 丢弃 (不推理、不回调)
       └─ 帧%watch_skip=0: NPU推理 → 后处理 → 回调Pipeline

ALERT: tryGetFrame每帧 → tickAlertFrame
       ├─ 帧%alert_skip≠0: 缓存检测框 → 后处理 → 回调Pipeline (compose+record)
       └─ 帧%alert_skip=0: NPU推理 → 后处理 → 回调Pipeline (compose+record)
```

### 3.4 Pipeline 简化

删除了 pipeline 中的：
- `watch_frame_count_` 成员
- `watch_frame_count_ % watch_frame_skip != 0 → return` 跳帧逻辑
- `tickWatchFrame()` / `tickAlertFrame()` 调用（移到推理引擎）
- WATCH FPS tick 移到推理引擎

Pipeline 的 `onInferResult` 变得纯粹：
- WATCH：检查 alert 触发条件
- ALERT：compose + record + 检查退出条件

---

## 四、问题与修复

### 4.1 FPS 计算错误：直接相加

**现象**：`total_fps = watch_fps + alert_fps`

**问题**：`watch_fps` 和 `alert_fps` 都用总运行时间做分母，直接相加无意义。

**修复**：新增 `enterWatch()`/`enterAlert()` 分别累计各状态时长。

```cpp
void enterWatch() {
    if (alert_active_) {
        alert_elapsed_ms_ += (now - state_enter_time_);  // 累计 ALERT 时长
        alert_active_ = false;
    }
    state_enter_time_ = now;
    watch_active_ = true;
}
```

输出变为：

```
WATCH 时长 : 45.2 秒, 251 帧, 5.55 fps (含跳帧)
ALERT 时长 : 18.3 秒, 276 帧, 15.08 fps
总运行时间 : 63.5 秒, 总计 527 帧, 8.30 fps
```

### 4.2 跳帧复用检测框 → tracker 死循环 & hold_time 不触发（详见 `hold_time不触发/phenomenon.md`）

#### 修复 1：跳帧不跑 tracker

跳帧时跳过 tracker/proximity/behavior 更新，从 `last_full_result` 复制状态：

```cpp
if (task.use_cached) {
    result.frame            = drawBoxesOnly(cframe.frame, det);    // 只画框
    result.tracks           = ctx.last_full_result.tracks;          // 复用
    result.proximity_states = ctx.last_full_result.proximity_states;// 复用
    result.alert_triggered  = ctx.last_full_result.alert_triggered; // 复用
}
```

#### 修复 2：无人时立即 reset（关键）

NPU 检测到零个 person box 时，直接 `tracker->reset()` + `proximity->reset()`：

```cpp
// processResult() 中
if (detections.empty()) {
    ctx.tracker->reset();     // 立即清除所有 track
    ctx.proximity->reset();   // 立即清除靠近状态
    result.alert_triggered = false;
    result.frame = /* 空帧，无检测框 */;
    return result;
}
```

**原理**：即使跳帧不碰 tracker，新鲜帧 NPU 空检测后，旧 track 仍存活（等 `max_age` 递减），其**旧坐标**被 proximity 误判为"仍靠近"。

`max_age=30 × alert_frame_skip=5 = 150 帧 ≈ 6 秒` 才清 track + `hold_time=2s` = **8~10 秒**延迟。

修复后：人消失 → 下个新鲜推理帧（最多 `alert_frame_skip` 帧后）→ 立即清除 → hold_time 2 秒 → 退出。

---

## 五、配置参数汇总

```ini
# default.config

# ---- 双模式策略 ----
watch_frame_skip = 10            # WATCH: 每 N 帧推理一次
alert_frame_skip = 5             # ALERT: 每 N 帧 NPU 推理一次 (每帧都合成+录制)
proximity_area_ratio = 0.12      # bbox 面积占比 > 此值 → "靠近"
alert_hold_time_ms = 2000        # ALERT→WATCH: 无人靠近持续此时间后退出 (ms)

# ---- 跟踪器参数 ----
tracker_max_age = 5              # 最大丢失推理帧数后删除 track
tracker_min_hits = 2             # 最小连续命中数确认 track
# 注意: NPU 检测到零人时 tracker/proximity 立即 reset，不受 max_age 影响
```

---

## 六、涉及文件汇总

| 文件 | 改动 |
|------|------|
| `utils/performance.h` | StatsCollector 单例（采集/推理/录制延迟 + FPS + 丢帧 + 状态时长） |
| `main.cpp` | 退出时 `printStats()` + `saveToFile("log/YYYY-MM-DD.log")` |
| `capture/stream_loader.cpp` | 采集计时 + 丢帧统计 |
| `capture/file_reader.cpp` | 采集计时 + 丢帧统计 |
| `capture/local_camera_reader.cpp` | 采集计时 + 丢帧统计 |
| `inference/inference_engine.h` | `alert_mode_` + `setAlertMode()` + `last_full_result` + `drawBoxesOnly()` |
| `inference/inference_engine.cpp` | 模式感知跳帧 + FPS 计数 + 无人立即 reset + 跳帧复用缓存 |
| `pipeline/pipeline.h` | 移除 `watch_frame_count_` |
| `pipeline/pipeline.cpp` | 移除 WATCH 跳帧 + `enterWatch/enterAlert` 调用 + `setAlertMode` 通知 |
| `recording/recorder.h` | 新增 `EncodeTask` 结构体 |
| `recording/recorder.cpp` | 录制全链路延迟计时 |
| `config/app_config.h` | 新增 `alert_frame_skip`/`tracker_max_age`/`tracker_min_hits` |
| `config/app_config.cpp` | 解析新配置项 |
| `default.config` | 新增配置项及注释 |

---

## 七、最终数据流

### WATCH 模式 (`watch_frame_skip=10`)

```
采集 → FrameBuffer ─┬─ 帧1: 取出 → tickWatch → NPU推理 → 后处理 → 回调 → 检查alert
                    ├─ 帧2-10: 取出 → tickWatch → 丢弃(不推理不回调)
                    ├─ 帧11: 取出 → tickWatch → NPU推理 → 后处理 → 回调 → 检查alert
                    └─ ...
```

### ALERT 模式 (`alert_frame_skip=5`)

```
采集 → FrameBuffer ─┬─ 帧1: 取出 → tickAlert → NPU推理(新) → 后处理 → 回调 → compose+record → 缓存last_full_result
                    ├─ 帧2: 取出 → tickAlert → drawBoxesOnly → 复用last_full_result → 回调 → compose+record (不碰tracker!)
                    ├─ 帧3-5: 同上
                    ├─ 帧6: 取出 → tickAlert → NPU推理(新) → ...
                    └─ ...

无人检测:
  帧N(新鲜): NPU=空 → tracker.reset() + proximity.reset() → alert_triggered=false
  帧N+1~N+4(跳帧): 复用last_full_result → alert_triggered=false → hold_time开始倒计时
  hold_time到期 → exitAlert()
```
![alt text](d48e8048010d6d3819317d45a6af1dbd.png)