# `src/streaming/` — 推流与文件传输模块

ALERT 结束后将保存的 2×2 合成 MP4 文件推送到 RTMP 服务器，或通过 TCP 发送给连接的客户端。

## 文件

| 文件 | 说明 |
|------|------|
| [stream_pusher.h](stream_pusher.h) | RTMP 推流器接口 |
| [stream_pusher.cpp](stream_pusher.cpp) | 推流实现: 阻塞等待 → 读取 MP4 → RTMP 发送 |
| [file_sender.h](file_sender.h) | TCP 文件发送服务器 — LPD 二进制协议 |
| [file_sender.cpp](file_sender.cpp) | 文件发送实现: 后台监听 + 独立发送线程 |

## StreamPusher — RTMP 推流

### 数据流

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

### 接口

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

### 线程模型

- **1 个独立后台线程**: 阻塞等待推流任务
- Pipeline 通过 `FrameBuffer<StreamTask>` 提交任务 (非阻塞)
- 推流期间如有新任务，排队等待

### 配置

```ini
enable_rtmp = true
rtmp_url = rtmp://192.168.1.200/live/stream
```

播放端拉流:
```bash
ffplay rtmp://192.168.1.200/live/stream
```

## FileSender — TCP 文件发送

ALERT 结束后通过 TCP 将录制的 MP4 文件发送给所有连接的 `lpd_client`。
与推流独立——两者可同时启用，也可只启用一种。

### 协议

LPD 二进制协议 (magic `"LPDC"`)，自定义文件传输帧格式。

### 数据流

```
Pipeline (退出 ALERT 后)
  │  file_sender_->sendFile(mp4_path)
  ▼
FileSender (后台 accept 线程 + 每客户端独立 send 线程)
  │
  ├── acceptLoop(): 监听端口, 接受新客户端连接
  │
  └── clientSendLoop(client): 等待文件入队 → sendFileTo(fd, path)
        ├── 打开 MP4 文件
        ├── 发送 LPD 协议头 (magic + file_size + filename)
        ├── 循环发送文件数据块
        └── 发送结束标记 → 等待下一个文件
```

### 接口

```cpp
FileSender sender;
sender.initialize(config);         // 读取 TCP 端口
sender.start();                    // 启动 accept 线程

// ALERT 结束后:
sender.sendFile("clips/alert_20260726_143052.mp4");  // 非阻塞, 广播给所有客户端

sender.stop();                     // 断开所有客户端 + 关闭监听
```

### 线程模型

- **1 个 accept 线程**: 监听端口，接受客户端连接
- **每客户端 1 个 send 线程**: 独立发送文件，互不阻塞
- Pipeline 调用 `sendFile()` 仅将文件路径入队 (非阻塞)

### 配置

```ini
enable_file_sender = true
file_sender_port = 19100
```
