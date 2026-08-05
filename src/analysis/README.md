# `src/analysis/` — 分析模块

靠近度判断 + 行为分析，纯 CPU 逻辑。从 Python `face_detection/modules/` 直接翻译。

## 文件

| 文件 | 说明 |
|------|------|
| [proximity.h](proximity.h) | 靠近度判断 — 基于 bbox 面积占比 |
| [proximity.cpp](proximity.cpp) | 滑动窗口 + 线性回归计算靠近速度 |
| [behavior.h](behavior.h) | 行为分析器 — 启发式规则分类 (6 种标签) |
| [behavior.cpp](behavior.cpp) | 基于速度历史的 6 种行为分类 |

## ProximityMonitor

```
输入: vector<Track> (当前帧跟踪结果, 坐标在 640×640 空间)
输出: map<track_id, ProximityState>

ProximityState:
  .area_ratio     → bbox面积 / (640×640)  (0.0 ~ 1.0)
  .is_close       → area_ratio >= PROXIMITY_AREA_RATIO (默认 0.12)
  .approach_speed → 面积占比历史的线性回归斜率 (正=靠近, 负=远离)

内部:
  每 track 维护最近 30 帧面积占比的滑动窗口
  线性回归: y = a·x + b, a = approach_speed
```

> 当前使用 bbox 面积占比作为距离代理指标，无需深度传感器。
> bbox 越大 = 人越近，对正面靠近场景足够有效。

### 与 Pipeline 联动

`ProximityState::is_close` 是 ALERT 触发条件之一:

```
InferResult::alert_triggered = any(track → ProximityState::is_close)
```

Pipeline 中将其与 `GyroReader::isShaking()` 做 OR 逻辑，任一为真即触发 ALERT。

## BehaviorAnalyzer

```
输入: vector<Track> + map<track_id, ProximityState>
输出: map<track_id, BehaviorResult>

BehaviorResult:
  .label      → "approaching" | "departing" | "close"
               | "stationary" | "lingering" | "detected"
  .confidence → 0.0 ~ 1.0 (基于速度符号一致性)

分类规则:
  approaching  — avg_speed > +threshold (连续靠近)
  departing    — avg_speed < -threshold (连续远离)
  close        — is_close && |avg_speed| < threshold
  stationary   — |avg_speed| < threshold*0.5 (几乎静止)
  lingering    — 速度在一定范围内波动 (徘徊)
  detected     — 数据不足, 无法判断 (跟踪历史不够)

置信度计算:
  符号一致性: 同符号帧占比 × 70% + 基础 30%
  样本量因子: 滑动窗口填充率
```

## 使用方式

```cpp
// 初始化 (frame_size = 640×640)
ProximityMonitor prox;
prox.setFrameSize(640, 640);

BehaviorAnalyzer behavior;
// 可选: 自定义靠近速度阈值
// BehaviorAnalyzer::Config cfg;
// cfg.approach_speed_threshold = 0.002f;
// BehaviorAnalyzer behavior(cfg);

// 每帧调用 (InferenceEngine::processResult 内部)
auto tracks = tracker.update(detections);
auto states = prox.update(tracks);
auto results = behavior.analyze(tracks, states);
```
