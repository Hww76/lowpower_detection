# `src/capture/` — 采集模块

多路视频采集，支持四种输入模式：实时摄像头 (RTSP/V4L2)、MIPI 摄像头、USB 摄像头和本地 MP4 文件。
所有模式通过 `CaptureManager` 统一管理，对外接口一致。

## 文件

| 文件 | 说明 |
|------|------|
| [capture_manager.h](capture_manager.h) | 多路采集管理器 — 按配置 mode 自动分配实现类 |
| [capture_manager.cpp](capture_manager.cpp) | 管理器的实现：创建通道、启动/停止所有线程 |
| [stream_loader.h](stream_loader.h) | 单路流加载器 — FFmpeg 解封装 + MPP 硬件解码 |
| [stream_loader.cpp](stream_loader.cpp) | 流加载器实现 |
| [file_reader.h](file_reader.h) | 单路文件读取器 — OpenCV VideoCapture 读本地 MP4 |
| [file_reader.cpp](file_reader.cpp) | 文件读取器实现 |
| [local_camera_reader.h](local_camera_reader.h) | 本地摄像头读取器 — V4L2 采集 (MIPI/USB) |
| [local_camera_reader.cpp](local_camera_reader.cpp) | V4L2 帧循环: dequeue → RGA 转换 → FrameBuffer |
| [v4l2_capture.h](v4l2_capture.h) | V4L2 MMAP 底层封装 — open/set_fmt/reqbufs/dequeue |
| [v4l2_capture.cpp](v4l2_capture.cpp) | V4L2 ioctl 实现 (Single-plane + Multi-plane) |
| [bgr_frame.h](bgr_frame.h) | BGR 帧数据结构 + 预分配工作区 |
| [bgr_frame.cpp](bgr_frame.cpp) | BGR 工作区实现 |
| [rga_convert.h](rga_convert.h) | V4L2 采集帧 → BGR 转换 (RGA 硬件) |
| [rga_convert.cpp](rga_convert.cpp) | RGA YUV→BGR + 镜像/旋转 实现 |

## 架构

```
CaptureManager
 ├── Channel[0]
 │    ├── CameraConfig.mode == CAMERA      → StreamLoader
 │    ├── CameraConfig.mode == FILE_MP4     → FileReader
 │    ├── CameraConfig.mode == MIPI_CAMERA → LocalCameraReader
 │    └── CameraConfig.mode == USB_CAMERA  → LocalCameraReader
 ├── Channel[1] ...
 ├── Channel[2] ...
 └── Channel[3] ...
        │
        ▼
   FrameBuffer<ChannelFrame>  (每路独立有界队列, capacity=源帧率)
```

## 四种采集模式

| 模式 | 实现类 | 输入源 | 解码方式 | 硬件加速 |
|------|--------|--------|---------|---------|
| `CAMERA` | `StreamLoader` | RTSP/RTMP/V4L2 编码流 | FFmpeg 解封装 + **MPP 硬解码** + **RGA YUV→BGR** | MPP + RGA |
| `FILE_MP4` | `FileReader` | 本地 MP4 文件 | OpenCV VideoCapture 软解码 | — (仅开发/测试用) |
| `MIPI_CAMERA` | `LocalCameraReader` | MIPI 摄像头 raw 帧 | V4L2 MMAP dequeue + **RGA YUV→BGR** | RGA |
| `USB_CAMERA` | `LocalCameraReader` | USB 摄像头 raw 帧 | V4L2 MMAP dequeue + **RGA YUV→BGR** | RGA |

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

## LocalCameraReader 数据流 (MIPI/USB)

```
/dev/videoX (MIPI/USB)
  → V4L2Capture::open()            # VIDIOC_QUERYCAP → S_FMT → REQBUFS(MMAP)
  → V4L2Capture::start()           # VIDIOC_STREAMON
  → 循环:
      V4L2Capture::dequeue()       # VIDIOC_DQBUF → CapturedFrame (NV12/YUYV)
      RGA convertCapturedFrameToBgr()  # YUV→BGR 硬件转换 + 镜像/旋转
      cv::Mat 封装 BgrFrame
      FrameBuffer::push(ChannelFrame)
      V4L2Capture::requeue()       # VIDIOC_QBUF
```

> **MIPI fallback**: 当配置 `mipi_fallback=true` 时，若主节点打开失败，自动尝试 `fallback_nodes` 列表中的候选 `/dev/videoX` 节点。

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
