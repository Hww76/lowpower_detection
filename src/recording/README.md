# `src/recording/` — 录像模块

ALERT 状态下将 2×2 合成帧 (1280×1080 BGR) 硬件编码保存为 MP4。

## 文件

| 文件 | 说明 |
|------|------|
| [recorder.h](recorder.h) | 录像器接口 — MPP H.264 编码 + FFmpeg MP4 mux |
| [recorder.cpp](recorder.cpp) | 录像器实现 |

## 数据流

```
Pipeline (ALERT 模式)
  │  composeGrid() → 1280×1080 BGR 合成帧
  ▼
Recorder::write(composite_frame)
  │
  ├── MppEncoder::encodeFrame(bgr, 1280, 1080)
  │     ├── [RGA] imcvtcolor(BGR → YUV420P)     # 硬件颜色空间转换
  │     ├── mpp_encode_put_frame()               # MPP H.264 编码
  │     └── mpp_encode_get_packet() → H.264 NAL  # 取编码输出
  │
  ├── 包装为 AVPacket (pts/dts)
  └── av_interleaved_write_frame()               # FFmpeg MP4 写入
```

## 接口

```cpp
Recorder rec;
rec.initialize(config);              // 创建 clips/ 目录

// ALERT 开始
rec.start();                         // 打开 clips/alert_YYYYMMDD_HHMMSS.mp4
                                     // → MPP 编码器 (1280×1080 H.264)
                                     // → FFmpeg MP4 muxer

// ALERT 期间
rec.write(composite_frame);          // 逐帧编码 + 写入

// ALERT 结束
std::string path = rec.stop();       // 刷新编码器 → 写 MP4 trailer → 返回路径
// → path = "clips/alert_20260726_143052.mp4"
```

## 编码参数

| 参数 | 值 | 来源 |
|------|-----|------|
| 分辨率 | 1280×1080 | `config.output_width/height` |
| 帧率 | 25 fps | `config.output_fps` |
| 码率 | 2 Mbps (VBR) | `config.stream_bitrate` |
| 编码器 | H.264 Baseline | MPP 硬件编码 |
| 封装 | MP4 | FFmpeg avformat |

## 硬件加速

- **MPP 编码**: RK3588 硬编码 H.264，比 CPU 软编码快 10× 以上
- **RGA 颜色转换**: BGR → YUV420P，比 `cv::cvtColor` 快 3~5×
- RGA 失败自动回退 OpenCV 软件转换

## 输出

```
clips/
 └── alert_20260726_143052.mp4   # H.264 编码, 1280×1080, 25fps
```

## 与 Pipeline 联动

Recorder 的完整生命周期由 Pipeline 状态机驱动:

```
Pipeline::enterAlert()
  → Recorder::start()             # 创建新 MP4 文件

Pipeline::onInferResult() [ALERT]
  → composeGrid()                 # 4×640×640 → 1280×1080
  → Recorder::write(composite)    # 逐帧写入

Pipeline::exitAlert()
  → path = Recorder::stop()       # 收尾 MP4 → 返回文件路径
  → StreamPusher::pushTask(path)  # 推流
  → FileSender::sendFile(path)    # TCP 发送 (可选)
```
