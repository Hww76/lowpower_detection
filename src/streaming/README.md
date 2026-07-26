# `src/streaming/` — 推流模块

ALERT 结束后将保存的 2×2 合成 MP4 文件推送到 RTMP 服务器。

## 文件

| 文件 | 说明 |
|------|------|
| [stream_pusher.h](stream_pusher.h) | RTMP 推流器接口 |
| [stream_pusher.cpp](stream_pusher.cpp) | 推流实现: 阻塞等待 → 读取 MP4 → RTMP 发送 |

## 数据流

```
Pipeline (退出 ALERT 后)
  │  stream_pusher_->pushTask({file_path})
  ▼
StreamPusher::pushLoop() (独立线程, 阻塞等待)
  │
  ├── waitAndPop(StreamTask)
  │
  ├── avformat_open_input(mp4_file)      # 打开已保存的 MP4
  ├── avformat_alloc_output_context2(flv) # 创建 RTMP 输出 (FLV 封装)
  ├── 复制视频流参数 (H.264 → RTMP)
  ├── avio_open(rtmp_url)               # 连接 RTMP 服务器
  ├── avformat_write_header()
  │
  ├── 循环: av_read_frame → av_interleaved_write_frame
  │
  └── av_write_trailer → 关闭连接
```

## 接口

```cpp
StreamPusher pusher;
pusher.initialize(config);         // 读取 RTMP URL
pusher.start();                    // 启动推流线程

// Pipeline 提交任务 (非阻塞)
StreamTask task;
task.file_path = "clips/alert_20260726_143052.mp4";
pusher.pushTask(task);

// 推流完成后回到等待状态
pusher.stop();
```

## 线程模型

- **1 个独立后台线程**: 阻塞等待推流任务
- Pipeline 通过 `FrameBuffer<StreamTask>` 提交任务 (非阻塞)
- 推流期间如有新任务，排队等待

## 配置

```ini
enable_rtmp = true
rtmp_url = rtmp://192.168.1.200/live/stream
```

播放端拉流:
```bash
ffplay rtmp://192.168.1.200/live/stream
```
