# hold_time 不触发 & track 无法清除
现在进入alert的策略是某人被识别的fps次数累计达到阈值则记录，清除追踪也是每次识别不存在时逐渐递减。但是现在存在跳帧，应该减小阈值，此外，我希望的是有识别到人就进入alert，清除该人的id的阈值减小。还有就是如果hold_time和识别帧率有关的话也应该修改。hold_time应该是定时器，当时间到时，记录的检测结果中是无人就切换回watch状态

## 现象

配置 `alert_frame_skip = 5` 后，ALERT 状态无法自动退回 WATCH。即使画面中已无人，
`last_close_time_ms_` 一直被刷新，`shouldExitAlert()` 始终返回 false。

同时 tracker 中的 track 也无法被正常清除——人已离开画面，track 却长期存活。

## 根因分析

### 原来的处理流程

ALERT 模式下，`inference_engine.cpp:inferLoop()` 每帧都从 FrameBuffer 取帧：

```
帧 N (新鲜推理): tryGetFrame → NPU检测 → 后处理(跟踪/靠近/行为) → 回调Pipeline → compose+record
帧 N+1~N+4 (跳帧): tryGetFrame → 复用缓存DetectResult → 后处理(跟踪/靠近/行为) → 回调Pipeline → compose+record
帧 N+5 (新鲜推理): tryGetFrame → NPU检测 → ...
```

跳帧时缓存的上一次 NPU 检测结果**仍然包含检测框**（因为上次推理时确实有人）。
这个缓存结果被传入 `processResult()`，完整走了一遍：

```
convertDetections(det) → tracker->update() → proximity->update() → behavior->analyze() → 画框
```

### 死循环机制

假设 `alert_frame_skip = 5`，在帧 10 时人离开画面：

| 帧 | 类型 | detection | tracker age | proximity | alert_triggered |
|----|------|-----------|-------------|-----------|-----------------|
| 10 | 新鲜 | 无人 | age-- | is_close=false | false |
| 11 | 缓存 | 有人(帧6缓存) | **age++** | **is_close=true** | **true** ← 问题! |
| 12 | 缓存 | 有人(帧6缓存) | **age++** | **is_close=true** | **true** |
| 13 | 缓存 | 有人(帧6缓存) | **age++** | **is_close=true** | **true** |
| 14 | 缓存 | 有人(帧6缓存) | **age++** | **is_close=true** | **true** |
| 15 | 新鲜 | 无人 | age-- | is_close=false | false |
| 16 | 缓存 | 有人(帧6缓存) | **age++** | **is_close=true** | **true** |
| ... | ... | ... | ... | ... | ... |

帧 11~14 用帧 6 的缓存结果（帧 6 时人还在），导致：

1. **tracker age toggle**：新鲜帧 age--，缓存帧 age++，track 永远徘徊在 0 以上，无法清除
2. **`last_close_time_ms_` 持续刷新**：缓存结果 `alert_triggered=true` → Pipeline `onInferResult` 反复更新 `last_close_time_ms_` → `shouldExitAlert()` 永远不满足 `now - last_close_time_ms_ >= hold_time`

### 第二个根因：zombie track

即使跳帧不再更新 tracker（修复 1），新鲜推理帧仍有问题：

```
帧10(新鲜): NPU=空boxes → tracker更新(空) → 旧track age--(29→28)
            → proximity: 用旧track的坐标(上次匹配时的人位置)算area_ratio
            → is_close 仍为 TRUE！(旧坐标表明当时人很近)
            → last_full_result.alert_triggered = TRUE
帧11~14(跳帧): 复制 last_full_result → alert_triggered=TRUE
```

`max_age=30` 需要 30 个新鲜推理帧才能删掉 zombie track，配合 `alert_frame_skip=5`：
- 30 × 5 = 150 帧 ≈ 6 秒（仅 track 清除）
- + hold_time 2 秒
- ≈ 8~10 秒 → 与"第 8 秒人消失、第 18 秒退出"吻合

## 解决方案

### 修复 1: 跳帧跳过 tracker

**跳帧时不跑 tracker/proximity，直接复用上次完整推理的 `InferResult`。**

跳帧只做两件事：
1. 在新帧上画缓存的检测框（画面连续性）
2. 复制上次完整推理的 `tracks` / `proximity_states` / `alert_triggered`

这样 tracker 和 proximity 只在新鲜推理帧更新，不会被缓存结果污染。

### 修复 2: 无人时立即 reset (关键)

NPU 检测到**零个 person box**时，直接重置 tracker 和 proximity，不等待 `max_age` 递减：

```cpp
// processResult() 中，convertDetections 之后:
if (detections.empty()) {
    ctx.tracker->reset();     // 立即清除所有 track
    ctx.proximity->reset();   // 立即清除靠近状态
    result.alert_triggered = false;
    result.frame = /* 空帧，无检测框 */;
    return result;
}
```

这样：人消失 → 下一个新鲜推理帧（最多 `alert_frame_skip` 帧后）→ tracker/proximity 立即清除 → `alert_triggered=false` → hold_time 开始倒计时 → 2 秒后退出。

**跳帧时不跑 tracker/proximity，直接复用上次完整推理的 `InferResult`。**

跳帧只做两件事：
1. 在新帧上画缓存的检测框（画面连续性）
2. 复制上次完整推理的 `tracks` / `proximity_states` / `alert_triggered`

这样 tracker 和 proximity 只在新鲜推理帧更新，不会被缓存结果污染。

### 修改后的流程

```
帧 N (新鲜推理): tryGetFrame → NPU检测 → processResult(跟踪+靠近+行为+画框) → 缓存InferResult → 回调Pipeline
帧 N+1~N+4 (跳帧): tryGetFrame → drawBoxesOnly(只画框) → 复制缓存InferResult的tracks/proximity/alert → 回调Pipeline
帧 N+5 (新鲜推理): tryGetFrame → NPU检测 → ...
```

### 关键代码

**`inference_engine.cpp:inferLoop()` Phase 2**:

```cpp
if (task.use_cached) {
    // 跳帧: 只画框，不更新 tracker/proximity
    InferResult result;
    result.frame            = drawBoxesOnly(cframe.frame, det);
    result.tracks           = ctx.last_full_result.tracks;           // 复用
    result.proximity_states = ctx.last_full_result.proximity_states; // 复用
    result.alert_triggered  = ctx.last_full_result.alert_triggered;  // 复用
    // → hold_time 和 tracker 不受缓存结果影响
} else {
    // 新鲜推理: 完整后处理
    InferResult result = processResult(cframe, det);
    ctx.last_full_result = result;  // 缓存供后续跳帧复用
}
```

**新增 `drawBoxesOnly()`**：只做画面缩放+画框，不碰 tracker/proximity/behavior。

### 修复后的行为

| 帧 | 类型 | 行为 |
|----|------|------|
| 10 | 新鲜 | 无人 → tracker age-- → alert_triggered=false → last_close_time_ms_ 停止刷新 |
| 11 | 缓存 | 复用帧10的 alert_triggered=false → 不刷新 last_close_time_ms_ |
| 12 | 缓存 | 同上 |
| ... | ... | hold_time 倒计时正常进行... |
| N | - | `now - last_close_time_ms_ >= hold_time` → exitAlert() ✓ |

### 配套配置

新增 tracker 可配参数，跳帧越大值应越小：

```ini
# default.config
tracker_max_age = 30      # 丢失 N 个推理帧后删除 track
tracker_min_hits = 3      # 连续命中 N 个推理帧后确认 track
```

## 涉及文件

| 文件 | 改动 |
|------|------|
| [inference_engine.h](src/inference/inference_engine.h#L92-L99) | `ChannelInferContext` 新增 `last_full_result` 缓存 |
| [inference_engine.cpp](src/inference/inference_engine.cpp#L222-L250) | Phase 2 区分新鲜/缓存帧处理 |
| [inference_engine.cpp](src/inference/inference_engine.cpp#L362-L398) | 新增 `drawBoxesOnly()` 方法 |
| [app_config.h](src/config/app_config.h#L112-L113) | 新增 `tracker_max_age` / `tracker_min_hits` |
| [app_config.cpp](src/config/app_config.cpp#L153-L154) | 解析新配置项 |
| [default.config](default.config#L112-L114) | 新增 tracker 参数配置 |
