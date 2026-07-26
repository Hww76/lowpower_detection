# `src/capture/` — 采集模块

多路视频采集，支持实时摄像头 (RTSP/V4L2) 和本地 MP4 文件两种输入模式。
两种模式通过 `CaptureManager` 统一管理，对外接口一致。

## 文件

| 文件 | 说明 |
|------|------|
| [capture_manager.h](capture_manager.h) | 多路采集管理器 — 按配置 mode 自动分配实现类 |
| [capture_manager.cpp](capture_manager.cpp) | 管理器的实现：创建通道、启动/停止所有线程 |
| [stream_loader.h](stream_loader.h) | 单路流加载器 — FFmpeg 解封装 + MPP 硬件解码 |
| [stream_loader.cpp](stream_loader.cpp) | 流加载器实现 |
| [file_reader.h](file_reader.h) | 单路文件读取器 — OpenCV VideoCapture 读本地 MP4 |
| [file_reader.cpp](file_reader.cpp) | 文件读取器实现 |

## 架构

```
CaptureManager
 ├── Channel[0]
 │    ├── CameraConfig.mode == CAMERA  → StreamLoader
 │    └── CameraConfig.mode == FILE_MP4 → FileReader
 ├── Channel[1] ...
 ├── Channel[2] ...
 └── Channel[3] ...
        │
        ▼
   FrameBuffer<ChannelFrame>  (每路独立有界队列, capacity=源帧率)
```

## 两种采集模式

| 模式 | 实现类 | 输入源 | 解码方式 | 硬件加速 |
|------|--------|--------|---------|---------|
| `CAMERA` | `StreamLoader` | RTSP/RTMP/V4L2 | FFmpeg 解封装 + **MPP 硬解码** + **RGA YUV→BGR** | MPP + RGA |
| `FILE_MP4` | `FileReader` | 本地 MP4 文件 | OpenCV VideoCapture 软解码 | — (仅开发/测试用) |

## StreamLoader 数据流

```
RTSP/RTMP URL
  → avformat_open_input()          # 打开流
  → av_read_frame()                # 读 AVPacket (H.264/H.265)
  → h264_mp4toannexb BSF          # avcC → Annex B (H.264 专用)
  → MppDecoder::decode()           # MPP 硬件解码 → YUV NV12
  → RGA imcvtcolor(YUV→BGR)       # RGA 硬件颜色转换 (CPU fallback)
  → FrameBuffer::push(ChannelFrame) # 入队供推理线程消费
```

> **RGA 失败自动回退**: 当 `/dev/rga` 不可用时，自动用 `cv::cvtColor` (CPU) 完成 YUV→BGR 转换。

## FileReader 数据流

```
本地 MP4 文件
  → cv::VideoCapture::open()
  → 循环: cap >> frame            # BGR 帧
  → 帧率控制 (匹配源帧率)
  → 文件播完自动循环
  → FrameBuffer::push(ChannelFrame)
```

## 对外接口 (CaptureManager)

```cpp
CaptureManager mgr;
mgr.initialize(config);            // 创建所有通道
mgr.startAll();                    // 启动所有采集线程

// 推理模块使用:
ChannelFrame cf;
mgr.tryGetFrame(channel, cf);      // 非阻塞获取

FrameBuffer<ChannelFrame>* buf = mgr.getBuffer(channel);  // 直接访问缓冲队列
```
