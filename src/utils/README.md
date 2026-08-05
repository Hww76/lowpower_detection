# `src/utils/` — 公共基础设施

底层工具、数据结构、硬件加速封装。所有模块共享。

## 文件

| 文件 | 说明 |
|------|------|
| [types.h](types.h) | 公共数据结构 (Track, ProximityState, BehaviorResult, ChannelFrame, InferResult, StreamTask) |
| [frame_buffer.h](frame_buffer.h) | 线程安全有界阻塞队列 (模板类, 用于模块间通信) |
| [logger.h](logger.h) | 带时间戳/级别/线程ID 的日志宏 |
| [performance.h](performance.h) | 性能计时器 — 从参考工程复用 |
| [thread_pool.hpp](thread_pool.hpp) | 通用线程池 (dpool::ThreadPool) — 从参考工程复用，用于多 NPU 并行调度 |
| [memory_pool.hpp](memory_pool.hpp) | 预分配固定大小块内存池 — 从参考工程复用 |
| [dma_alloc.h](dma_alloc.h) | DMA 内存分配器接口 — 从参考工程复用 |
| [dma_alloc.cpp](dma_alloc.cpp) | DMA32 堆内存分配实现 (`/dev/dma_heap/system-uncached-dma32`) |
| [rga_helper.h](rga_helper.h) | RGA 硬件加速封装 — 单例, imresize/imcvtcolor |
| [rga_helper.cpp](rga_helper.cpp) | RGA 封装实现: DMA 缓冲区 + RGA API + CPU fallback |
| [mpp_decoder.h](mpp_decoder.h) | MPP 硬件解码器接口 |
| [mpp_decoder.cpp](mpp_decoder.cpp) | MPP 解码器实现 (rk_mpi init/decode) |
| [mpp_encoder.h](mpp_encoder.h) | MPP 硬件编码器接口 |
| [mpp_encoder.cpp](mpp_encoder.cpp) | MPP 编码器实现 (BGR→YUV RGA + H.264 编码) |

## 核心数据结构 (types.h)

```
模块间通信数据包:
  ChannelFrame   → capture → inference   (BGR 帧 + 通道ID + 时间戳)
  InferResult    → inference → pipeline   (带框帧 + tracks + proximity + behavior + alert_triggered)
  StreamTask     → pipeline → streaming   (MP4 文件路径)

检测/跟踪/分析:
  Track           → 跟踪结果 (track_id, xyxy, confidence)
  ProximityState  → 靠近状态 (area_ratio, is_close, approach_speed)
  BehaviorResult  → 行为分析 (label: 6种, confidence)
```

## FrameBuffer — 解耦利器

线程安全有界阻塞队列，所有模块间数据通信的基础：

```
Capture → FrameBuffer → Inference → Pipeline (回调)
Pipeline → FrameBuffer → Streaming
```

特性:
- 有界队列 (capacity 可配)，防止内存膨胀
- `push()` 阻塞直到有空位
- `waitAndPop()` 阻塞直到有数据
- `shutdown()` 优雅关闭 (唤醒所有等待线程)
- 支持移动语义

## RGA 硬件加速

```
RgaHelper (单例)
 ├── RgaHelper::get()           # 启动时检测 /dev/rga
 ├── isAvailable()              # RGA 是否可用
 ├── resize(src, dst)           # imresize (BGR → BGR)
 └── cvtColor(src, dst, code)  # imcvtcolor (BGR↔RGB)

RgaDma32Buffer (RAII)
 ├── ensure(bytes)              # 确保 DMA32 缓冲区 ≥ bytes
 ├── data() / fd() / handle()   # 访问底层资源
 └── release()                  # 释放 DMA 内存
```

所有 RGA 操作失败时自动回退 OpenCV (CPU)。

## ThreadPool — 多 NPU 并行调度

```
dpool::ThreadPool (header-only)
 ├── 构造函数指定线程数 (默认 4)
 ├── enqueue(fn) → std::future    # 提交任务, 返回 future
 └── 析构时自动 join 所有线程

InferenceEngine 使用方式:
 ├── ThreadPool(4) 创建 4 个工作线程
 ├── 4 路推理任务 enqueue → future
 └── 等待所有 future → Phase 2 串行后处理
```

## MPP 硬件编解码

```
MppDecoder
 ├── init(codec_type, fps)      # 初始化 H.264/H.265 解码器
 ├── setCallback(fn)            # 注册解码帧回调
 └── decode(pkt, size, eos)     # 送入压缩帧 → 回调输出 NV12 帧

MppEncoder
 ├── init(w, h, fps, bitrate)   # 初始化 H.264 编码器 (1280×1080)
 ├── encodeFrame(bgr, ...)      # BGR → RGA YUV → H.264 编码
 ├── encodeYuv(yuv, ...)        # YUV 直接编码
 ├── getHeader(...)             # 获取 SPS/PPS extradata
 └── release()                  # 释放资源
```

## 依赖外部

| 库 | 设备节点 | 用途 |
|----|---------|------|
| librga.so | `/dev/rga` | 硬件图像处理 (resize/cvtColor/compose) |
| librockchip_mpp.so | `/dev/mpp_service` | 硬件编解码 (H.264) |
| librknnrt.so | `/dev/rknpu` | NPU 推理 (inference 模块) |

## 日志

```cpp
LOG_DEBUG("frame index=%lld", frame_index);
LOG_INFO("Pipeline 初始化完成");
LOG_WARN("RGA resize 回退 CPU");
LOG_ERROR("无法打开输入: %s", url);
```
