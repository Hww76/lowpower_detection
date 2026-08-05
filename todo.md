# low_power_detection — 低功耗智能检测 C++ 项目计划

> **目标**: 将 Python `video_pipeline.py` 迁移为 C++，运行于 RK3588 开发板，支持 4 路摄像头采集解码、NPU 推理、告警录像、RTMP 推流。
> **参考工程**: `demo_multhread_decode_infer_mulmodel/`
> **创建日期**: 2026-07-26

---

## 1. 架构总览

```
┌─────────────────────────────────────────────────────────────────────┐
│                         main.cpp (入口)                              │
│  1. 加载 Config 单例 (.config 文件)                                   │
│  2. 创建 CaptureManager、InferenceEngine、Pipeline                   │
│  3. 启动所有线程，等待退出信号                                        │
└─────────────────────────────────────────────────────────────────────┘
                                    │
        ┌───────────────────────────┼───────────────────────────┐
        ▼                           ▼                           ▼
┌───────────────┐          ┌───────────────┐          ┌───────────────┐
│ Capture &     │  Frame   │  Inference    │  Path    │  Streaming    │
│ Decode        │──Buffer─▶│  & Analysis   │──Queue──▶│  (RTMP Push)  │
│ (4 channels)  │          │  (NPU)        │          │               │
└───────────────┘          └───────┬───────┘          └───────────────┘
                                   │
                            ALERT 时写入
                                   ▼
                          ┌───────────────┐
                          │  Recording    │
                          │  (MP4 Save)   │
                          └───────────────┘
```

### 解耦策略（核心设计）

| 边界 | 解耦方式 | 通信机制 |
|------|---------|---------|
| 采集解码 ↔ 推理 | `FrameBuffer` (线程安全有界队列) | 采集线程 push，推理线程 wait_and_pop |
| 推理 ↔ 推流 | `StreamQueue` (线程安全队列，传文件路径) | 推理线程 push 路径，推流线程 cond_wait 唤醒 |
| 配置 ↔ 所有模块 | `AppConfig` 全局单例 | 构造时从 `.config` 文件加载，只读访问 |

**设计原则**:
- 采集/解码、推理、推流三个模块各自独立线程，仅通过 buffer 通信
- 每个模块可独立编译、独立测试、独立替换
- 新增摄像头只需修改配置，不改代码

---

## 2. 目录结构

> **所有源码位于 `src/` 目录下**，按功能分目录管理。
> `CMakeLists.txt`、`default.config` 位于项目根目录。

~~```
low_power_detection/
│
├── CMakeLists.txt                   # 构建配置
├── default.config                   # 默认配置文件 (支持 camera + file 双模式)
│
├── src/                             # ===== 所有源码 =====
│   ├── main.cpp                     # 程序入口
│   ├── config/
│   │   ├── app_config.h             # ★ 支持 CaptureMode 枚举 (CAMERA / FILE_MP4)
│   │   └── app_config.cpp           # .config 解析 (含 camera{N}_mode 字段)
│   │
│   ├── capture/                     # 采集模块 — 两种采集方式
│   │   ├── stream_loader.h/.cpp     # CAMERA 模式: FFmpeg + MPP 硬解码 (RTSP/V4L2)
│   │   ├── file_reader.h/.cpp       # FILE 模式: OpenCV VideoCapture 读 MP4 ★新增
│   │   └── capture_manager.h/.cpp   # 管理器: 按 mode 自动选择实现类
│   │
│   ├── inference/
│   │   ├── rknn_detector.h/.cpp     # RKNN NPU 模型封装
│   │   ├── tracker.h/.cpp           # IoU 目标跟踪
│   │   └── inference_engine.h/.cpp  # 推理引擎 (轮询多路 buffer)
│   │
│   ├── analysis/
│   │   ├── proximity.h/.cpp         # 靠近度判断 (bbox 面积占比)
│   │   └── behavior.h/.cpp          # 行为分析 (启发式规则)
│   │
│   ├── recording/
│   │   └── recorder.h/.cpp          # MP4 录像 (OpenCV VideoWriter)
│   │
│   ├── streaming/
│   │   └── stream_pusher.h/.cpp     # RTMP 推流 (MPP 编码 + FFmpeg mux)
│   │
│   ├── pipeline/
│   │   └── pipeline.h/.cpp          # ★ 已实现: WATCH/ALERT 状态机
│   │
│   └── utils/
│       ├── types.h                  # 公共数据结构
│       ├── frame_buffer.h           # 线程安全有界阻塞队列
│       ├── memory_pool.hpp          # 预分配内存池 (从参考工程复用)
│       ├── thread_pool.hpp          # 通用线程池 (从参考工程复用)
│       ├── logger.h                 # 带时间戳日志宏
│       ├── performance.h            # 性能计时器 (从参考工程复用)
│       ├── mpp_decoder.h            # MPP 硬件解码器封装
│       └── mpp_encoder.h            # MPP 硬件编码器封装
│
├── models/                          # ★ 模型目录
│   └── person_detect.rknn           # 待放置 .rknn 模型文件
│
└── third_party/                     # 三方库 (符号链接指向)
    ├── rknn/                        # RKNN API
    ├── mpp/                         # Rockchip MPP
    ├── rga/                         # Rockchip RGA
    ├── ffmpeg-lite/                 # FFmpeg 精简版
    └── opencv4-1/                   # OpenCV
```~~

=======
2026-08-05 更新:

```
low_power_detection/
│
├── CMakeLists.txt                     # 构建配置
├── build.sh / build_rk3588.sh         # 构建脚本
├── run.sh / run_mp4.sh                # 运行脚本
│
├── config/                            # ===== 配置文件目录 =====
│   ├── default.config                 # 默认配置 (支持 camera/file/mipi/usb 四模式)
│   ├── mp4.config                     # MP4 文件输入示例配置
│   └── mp4_one.config                 # 单路 MP4 测试配置
│
├── src/                               # ===== 所有源码 =====
│   ├── main.cpp                       # 程序入口
│   ├── config/
│   │   ├── app_config.h               # ★ CaptureMode: CAMERA/FILE_MP4/MIPI_CAMERA/USB_CAMERA
│   │   └── app_config.cpp             # .config 解析 (含 tracker/gyro/file_sender/V4L2 字段)
│   │
│   ├── capture/                       # 采集模块 — 四种采集方式
│   │   ├── stream_loader.h/.cpp       # CAMERA 模式: FFmpeg + MPP 硬解码 (RTSP)
│   │   ├── file_reader.h/.cpp         # FILE 模式: OpenCV VideoCapture 读 MP4
│   │   ├── local_camera_reader.h/.cpp # MIPI/USB 模式: V4L2 本地摄像头采集
│   │   ├── v4l2_capture.h/.cpp        # V4L2 MMAP 底层封装 (ioctl/select/出队)
│   │   ├── bgr_frame.h/.cpp           # BGR 帧分配器 (DMA 或 malloc)
│   │   ├── rga_convert.h/.cpp         # RGA 格式转换 (YUYV/NV12→BGR + 旋转/镜像)
│   │   └── capture_manager.h/.cpp     # 管理器: 按 mode 自动选择实现类
│   │
│   ├── inference/
│   │   ├── rknn_detector.h/.cpp       # RKNN NPU 模型封装 (每 NPU 核心一个实例)
│   │   ├── tracker.h/.cpp             # IoU 目标跟踪
│   │   └── inference_engine.h/.cpp    # 多 NPU 并行推理引擎 (ThreadPool 调度)
│   │
│   ├── analysis/
│   │   ├── proximity.h/.cpp           # 靠近度判断 (bbox 面积占比 + 线性回归)
│   │   └── behavior.h/.cpp            # 行为分析 (6 种行为分类)
│   │
│   ├── recording/
│   │   └── recorder.h/.cpp            # MP4 录像 (MPP H.264 编码 + FFmpeg mux, 异步编码线程)
│   │
│   ├── streaming/
│   │   ├── stream_pusher.h/.cpp       # RTMP 推流 (MPP 编码 + FFmpeg mux)
│   │   └── file_sender.h/.cpp         # TCP 文件传输 (ALERT 录像发送给客户端)
│   │
│   ├── sensors/
│   │   └── gyro_reader.h/.cpp         # 六轴陀螺仪晃动检测 (input 子系统)
│   │
│   ├── pipeline/
│   │   └── pipeline.h/.cpp            # ★ 全局 WATCH/ALERT 状态机 + RGA 2×2 合成
│   │
│   └── utils/
│       ├── types.h                    # 公共数据结构 (含 EncodeTask/StreamTask)
│       ├── frame_buffer.h             # 线程安全有界阻塞队列
│       ├── memory_pool.hpp            # 预分配内存池
│       ├── thread_pool.hpp            # 通用线程池
│       ├── logger.h                   # 带时间戳日志宏
│       ├── performance.h              # StatsCollector 全局性能统计 (采集/推理/录制延迟)
│       ├── mpp_decoder.h/.cpp         # MPP 硬件解码器封装
│       ├── mpp_encoder.h/.cpp         # MPP 硬件编码器封装
│       ├── rga_helper.h/.cpp          # RGA 硬件加速 (imresize/imcvtcolor, CPU fallback)
│       └── dma_alloc.h/.cpp           # DMA32 堆内存分配器
│
├── models/                            # ★ 模型目录
│   └── person_detect.rknn             # RKNN 模型文件
│
└── thirdparty/                        # 三方库 (符号链接指向)
    ├── rknn/                          # RKNN API
    ├── mpp/                           # Rockchip MPP
    ├── rga/                           # Rockchip RGA
    ├── ffmpeg-lite/                   # FFmpeg 精简版
    └── opencv4-1/                     # OpenCV
```

### 2.1 采集双模式设计 ★

| 配置值 | 实现类 | 输入源 | 解码方式 |
|--------|--------|--------|---------|
| `camera{N}_mode = camera` | `StreamLoader` | RTSP / RTMP / V4L2 | FFmpeg 解封装 + MPP 硬解码 |
| `camera{N}_mode = file` | `FileReader` | 本地 MP4 文件 | OpenCV VideoCapture 读取 |

> 两种模式输出统一为 `ChannelFrame` → `FrameBuffer`，下游推理模块无需感知差异。

**FILE 模式配置示例 (4 路 MP4 文件仿真)**:
```ini
camera0_mode = file
camera0_url = assets/videos/channel0.mp4
camera1_mode = file
camera1_url = assets/videos/channel1.mp4
camera2_mode = file
camera2_url = assets/videos/channel2.mp4
camera3_mode = file
camera3_url = assets/videos/channel3.mp4
```

---

## 3. 数据流与线程模型

```
Thread: Capture[0..3]  (每路一个采集线程)
  │
  │  CAMERA 模式: FFmpeg av_read_frame → MPP hw decode → cv::Mat (BGR)
  │  FILE   模式: cv::VideoCapture >> frame → cv::Mat (BGR)         ★
  │
  ▼
┌─────────────────────────────────────────────┐
│  FrameBuffer[0..3]  (有界队列, capacity=4)   │
│  - 采集线程 push(ChannelFrame)               │
│  - 推理线程 wait_and_pop() → ChannelFrame   │
└─────────────────────────────────────────────┘
  │
  ▼
Thread: Inference  (1个推理线程，轮询4路buffer)
  │
  │  从 FrameBuffer[i] 取帧 → RKNN 推理 → 跟踪 → 靠近判断 → 行为分析
  │
  ├── WATCH 模式: 跳帧推理，结果用于监控
  │
  └── ALERT 模式:
       ├── Recorder.write(frame)  保存到 clips/alert_xxx.mp4
       ├── 退出 ALERT 时: recorder.stop() → 得到 mp4 文件路径
       └── StreamQueue.push(mp4_path)  唤醒推流线程
              │
              ▼
Thread: Streaming  (1个推流线程，阻塞等待)
  │
  │  StreamQueue.wait_and_pop(mp4_path)
  │  → 读取 mp4 文件 → MPP 编码 → RTMP/RTSP 推流
  │  → 推流完毕，等待下一个路径
  │
  ▼
  (回到等待)
```

### 线程清单

| 线程 | 数量 | 职责 |
|------|------|------|
| Capture | N (可配,默认4) | 每路摄像头一个, FFmpeg 拉流 + MPP 解码 |
| Inference | 1 | 轮询 4 路 FrameBuffer, NPU 推理 + 分析 |
| Streaming | 1 | 阻塞等待推流任务, MPP 编码推流 |
| Main | 1 | 初始化、信号处理、等待退出 |

> 推理线程也可以改为每路一个(共4个)，视 NPU 负载决定。初版先用 1 个轮询，简化同步。

---

## 4. 模块接口设计

### 4.1 Config 模块 — `config/app_config.h`

~~```cpp
// 全局单例 — C++11 线程安全静态局部变量
class AppConfig {
public:
    static AppConfig& getInstance();
    bool load(const std::string& config_path);  // 从 .config 文件加载

    // ---- 摄像头配置 ----
    enum class CaptureMode { CAMERA, FILE_MP4 };  // ★ 采集模式
    struct CameraConfig {
        CaptureMode mode = CaptureMode::CAMERA;  // camera 或 file
        std::string url;        // CAMERA: RTSP/V4L2  |  FILE: MP4路径
        int width = 1920;
        int height = 1080;
        int fps = 25;
        std::string codec = "h264";  // CAMERA 模式用: h264 / h265
    };
    std::vector<CameraConfig> cameras;
    int cameraCount() const;  // = cameras.size()

    // ---- 模型配置 ----
    std::string model_path = "models/person_detect.rknn";
    int img_size = 640;
    float conf_threshold = 0.4f;
    float nms_threshold = 0.45f;

    // ---- 双模式策略 ----
    int watch_frame_skip = 10;       // WATCH: 每 N 帧推理一次
    int alert_frame_skip = 1;        // ALERT: 每 N 帧推理一次
    float proximity_area_ratio = 0.12f; // bbox 面积占比 > 此值 → 靠近
    int alert_hold_time_ms = 2000;   // ALERT→WATCH: 无人靠近持续此时间后退出 (ms)

    // ---- 录像配置 ----
    std::string output_dir = "clips";
    std::string fourcc_codec = "mp4v";
    int output_fps = 25;
    int output_width = 1280;
    int output_height = 720;

    // ---- 推流配置 ----
    std::string rtmp_url = "rtmp://127.0.0.1/live/stream";
    std::string rtsp_url = "";
    int stream_bitrate = 2000000;
    bool enable_rtmp = true;
    bool enable_rtsp = false;

    // ---- 行为分析 ----
    float behavior_approach_speed_thresh = 0.002f;

    // ---- 系统 ----
    int npu_core_mask = 0;  // 0=auto, 1=core0, 2=core1, 3=core2
    bool headless = true;   // 无 GUI

private:
    AppConfig() = default;
    void parseLine(const std::string& key, const std::string& value);
};
```~~

=======
2026-08-05 更新:

```cpp
// 全局单例 — C++11 线程安全静态局部变量 (namespace lpd)
class AppConfig {
public:
    static AppConfig& getInstance();
    bool load(const std::string& config_path);
    bool loadFromDefault();  // 自动搜索 config 路径

    // ---- 摄像头配置 ----
    enum class CaptureMode { CAMERA, FILE_MP4, MIPI_CAMERA, USB_CAMERA };
    enum class FrameDropPolicy { DROP_OLDEST, DROP_NEWEST };

    struct CameraConfig {
        std::string name;                         // 标识名 (camera0, camera1, ...)
        CaptureMode mode = CaptureMode::CAMERA;
        std::string url;                          // CAMERA: RTSP | FILE: MP4路径 | V4L2: /dev/videoX
        int width = 0;                            // 0 = auto detect
        int height = 0;
        int fps = 25;
        std::string codec = "h264";               // CAMERA 模式用: h264 / h265

        // V4L2 MIPI/USB 摄像头配置
        std::string pixel_format = "nv12";        // nv12 / yuyv / bgr24
        int buffer_count = 4;                     // V4L2 MMAP 缓冲区数量
        bool set_format = true;                   // 是否主动 VIDIOC_S_FMT
        bool mirror = false;                      // 是否镜像
        int rotation = 0;                         // 0 / 90 / 180 / 270
        bool mipi_fallback = false;               // MIPI 节点失败后尝试候选节点
        std::vector<std::string> fallback_nodes;  // MIPI 候选 /dev/videoX 列表
    };
    std::vector<CameraConfig> cameras;
    int cameraCount() const;

    // ---- 模型配置 ----
    std::string model_path = "models/person_detect.rknn";
    int img_size = 640;
    float conf_threshold = 0.4f;
    float nms_threshold = 0.45f;

    // ---- 双模式策略 ----
    int watch_frame_skip = 10;
    int alert_frame_skip = 1;
    float proximity_area_ratio = 0.12f;
    int alert_hold_time_ms = 2000;

    // ---- 跟踪器参数 ----
    int tracker_max_age = 5;
    int tracker_min_hits = 2;

    // ---- 录像配置 ----
    std::string output_dir = "clips";
    int output_fps = 25;
    int output_width = 1280;
    int output_height = 1080;                       // 2×2 合成 1280×1080
    FrameDropPolicy recorder_frame_drop = FrameDropPolicy::DROP_OLDEST;

    // ---- 推流配置 ----
    std::string rtmp_url = "rtmp://127.0.0.1/live/stream";
    std::string rtsp_url = "";
    int stream_bitrate = 2000000;
    bool enable_rtmp = true;
    bool enable_rtsp = false;

    // ---- TCP 文件传输服务 ----
    bool enable_file_sender = false;
    int file_sender_port = 19100;

    // ---- 行为分析 ----
    float behavior_approach_speed_thresh = 0.002f;

    // ---- 六轴传感器 (陀螺仪晃动检测) ----
    bool gyro_enabled = false;
    float gyro_shake_threshold = 15.0f;
    int gyro_shake_confirm_ms = 200;
    int gyro_shake_quiet_ms = 2000;
    std::string gyro_device;
    std::string gyro_misc_device = "/dev/gyrosensor";
    std::string gyro_calib_sysfs = "/sys/class/sensor_class/gyro_calibration";

    // ---- 系统 ----
    int npu_core_mask = 0;
    bool headless = true;
    int frame_buffer_size = 4;                      // 每路缓冲帧数
};
```

### 4.2 Utils 模块 — `utils/types.h`

```cpp
// 公共数据结构 — 所有模块共享

struct Track {
    int track_id;
    float x1, y1, x2, y2;
    float confidence;
    // 计算属性
    float width()  const { return x2 - x1; }
    float height() const { return y2 - y1; }
    float area()   const { return width() * height(); }
};

struct ProximityState {
    int track_id;
    float area_ratio;        // bbox面积 / 帧面积
    bool is_close;           // area_ratio >= threshold
    float approach_speed;    // 面积变化率 (正=靠近)
};

struct BehaviorResult {
    int track_id;
    std::string label;       // "approaching"|"departing"|"close"|"stationary"|"lingering"
    float confidence;
};

struct ChannelFrame {
    int channel_id;
    cv::Mat frame;           // BGR 图像
    int64_t timestamp_ms;    // 采集时间戳
    int frame_index;         // 帧序号
};

struct InferResult {
    int channel_id;
    cv::Mat frame;           // 原始帧 (带绘制)
    std::vector<Track> tracks;
    std::map<int, ProximityState> proximity_states;
    std::map<int, BehaviorResult> behaviors;
    bool alert_triggered;    // 是否触发告警
    std::string mp4_path;    // 告警录像路径 (alert 退出时非空)
    int64_t timestamp_ms;
};

struct StreamTask {
    std::string file_path;   // MP4 文件路径
    int64_t timestamp_ms;
};
```

### 4.3 FrameBuffer — `utils/frame_buffer.h`

直接复用参考工程的 `FrameQueue<T>` 模板（已实现完整功能）:
- `push(T&&)` — 阻塞直到有空位，支持 shutdown
- `wait_and_pop(T&)` — 阻塞直到有数据，支持 shutdown
- `shutdown()` — 唤醒所有等待线程
- 有界队列，防止内存膨胀

### 4.4 Capture 模块 — `capture/capture_manager.h`

```cpp
class CaptureManager {
public:
    bool initialize(const AppConfig& config);
    void startAll();
    void stopAll();
    bool getFrame(int channel, ChannelFrame& frame);  // 阻塞获取
    int getChannelCount() const;
    FrameBuffer<ChannelFrame>* getBuffer(int channel);

private:
    bool createChannel(int channel_id, const CameraConfig& cam_cfg);

    struct ChannelContext {
        AppConfig::CameraConfig config;
        std::unique_ptr<FrameBuffer<ChannelFrame>> buffer;
        std::unique_ptr<StreamLoader> stream_loader;  // CAMERA 模式
        std::unique_ptr<FileReader>   file_reader;    // FILE 模式 ★
        std::thread thread;
    };
    std::vector<ChannelContext> channels_;
};
```

StreamLoader 核心流程 (CAMERA 模式):
1. `avformat_open_input()` → 打开 RTSP/RTMP/V4L2 设备
2. `av_read_frame()` → 读 H264/H265 包
3. MPP `decode()` → 硬件解码得到 YUV
4. RGA `cvtcolor` + `resize` → BGR cv::Mat
5. `buffer->push(ChannelFrame{...})`

FileReader 核心流程 (FILE 模式) ★:
1. `cv::VideoCapture::open(mp4_path)` → 打开 MP4 文件
2. `cap >> frame` → 读取 BGR 帧
3. 按源帧率限速 (避免倍速播放)
4. `buffer->push(ChannelFrame{...})`
5. 文件播完自动循环 (loop=true)

### 4.5 Inference 模块 — `inference/inference_engine.h`

~~```cpp
class InferenceEngine {
public:
    bool initialize(const AppConfig& config);
    void start(CaptureManager* capture);
    void stop();
    InferResult getLatestResult(int channel);  // 获取最新推理结果

    // 供 Pipeline 调用的回调
    using AlertCallback = std::function<void(int channel, bool enter_alert)>;
    using RecordFrameCallback = std::function<void(int channel, const cv::Mat& frame)>;
    void setAlertCallback(AlertCallback cb);
    void setRecordFrameCallback(RecordFrameCallback cb);

private:
    void inferLoop();  // 主循环: 轮询4路buffer → 推理 → 分析

    std::unique_ptr<RknnDetector> detector_;
    std::unique_ptr<Tracker> tracker_;
    std::unique_ptr<ProximityMonitor> proximity_;  // 4路各一个
    std::unique_ptr<BehaviorAnalyzer> behavior_;   // 4路各一个
    ThreadPool infer_pool_;  // 可选: 多模型并行推理
};
```~~

=======
2026-08-05 更新:

```cpp
class InferenceEngine {
public:
    using AlertCallback = std::function<void(int channel, bool enter_alert)>;
    using RecordFrameCallback = std::function<void(int channel, const cv::Mat& frame)>;
    using ResultCallback = std::function<void(const InferResult& result)>;

    bool initialize(const AppConfig& config);
    void start(CaptureManager* capture);
    void stop();

    void setAlertCallback(AlertCallback cb);
    void setRecordFrameCallback(RecordFrameCallback cb);
    void setResultCallback(ResultCallback cb);      // ★ 结果通过回调通知 Pipeline

    void setAlertMode(bool alert);                   // Pipeline 状态切换

private:
    void inferLoop();                                // Phase 1: 并行 NPU 检测 → Phase 2: 串行后处理
    InferResult processResult(const ChannelFrame& cframe, const DetectResult& det);
    cv::Mat drawBoxesOnly(const cv::Mat& frame, const DetectResult& det); // 跳帧画框

    // ★ 多 NPU 检测器池 (最多 3 个核心)
    static constexpr int MAX_NPU_CORES = 3;
    std::unique_ptr<RknnDetector> detectors_[MAX_NPU_CORES];
    std::mutex detector_mutexes_[MAX_NPU_CORES];     // 轮询互斥锁
    std::atomic<int> rr_counter_{0};                 // round-robin 计数器

    // ★ 每路独立的跟踪器 + 分析器上下文
    struct ChannelInferContext {
        std::unique_ptr<Tracker> tracker;
        std::unique_ptr<ProximityMonitor> proximity;
        std::unique_ptr<BehaviorAnalyzer> behavior;
        DetectResult last_detect_result;             // 缓存检测结果 (跳帧画框复用)
        InferResult last_full_result;                // 缓存完整推理结果 (复用 alert 状态)
    };
    std::vector<ChannelInferContext> channel_ctxs_;

    std::unique_ptr<dpool::ThreadPool> infer_pool_;  // 多 NPU 并行调度
    std::atomic<bool> alert_mode_{false};            // 当前 Pipeline 模式

    // 回调 (无 getLatestResult, 通过 ResultCallback 推送)
    AlertCallback alert_cb_;
    RecordFrameCallback record_cb_;
    ResultCallback result_cb_;
};
```

### 4.6 Recording 模块 — `recording/recorder.h`

~~```cpp
class Recorder {
public:
    bool start(int channel, int width, int height);  // 开始录制
    void write(int channel, const cv::Mat& frame);    // 写入帧
    std::string stop(int channel);                    // 停止录制, 返回文件路径
    bool isRecording(int channel) const;

private:
    struct RecordContext {
        cv::VideoWriter writer;
        std::string output_path;
        int frame_count = 0;
        int64_t start_time = 0;
    };
    std::map<int, RecordContext> contexts_;  // 每路独立录制
    mutable std::mutex mutex_;
};
```~~

=======
2026-08-05 更新:

```cpp
/// 编码任务: 帧数据 + 接收时间戳 (用于统计录制延迟)
struct EncodeTask {
    cv::Mat frame;
    std::chrono::steady_clock::time_point receive_time;
};

class Recorder {
public:
    bool initialize(const AppConfig& config);
    bool start();                                    // 开始录制 (无参数, 固定合成尺寸)
    void write(const cv::Mat& composite_frame);      // 写入 1280×1080 合成帧
    std::string stop();                              // 停止录制, 返回文件路径
    bool isRecording() const;
    void stopAll();

private:
    void encodeLoop();                               // 异步编码线程主循环

    // MPP H.264 硬编码器 + FFmpeg MP4 mux (替代 OpenCV VideoWriter)
    std::unique_ptr<MppEncoder> encoder_;
    AVFormatContext* fmt_ctx_ = nullptr;

    // ★ 异步编码队列 + 独立编码线程 (解决 ALERT 下编码阻塞推理线程)
    std::unique_ptr<FrameBuffer<EncodeTask>> encode_queue_;
    std::thread encode_thread_;

    FrameDropPolicy drop_policy_ = FrameDropPolicy::DROP_OLDEST;
    std::string output_path_;
};
```

### 4.7 Streaming 模块 — `streaming/stream_pusher.h`

~~```cpp
class StreamPusher {
public:
    bool initialize(const AppConfig& config);
    void start();    // 启动推流线程
    void stop();     // 停止推流线程
    void pushTask(const StreamTask& task);  // 提交推流任务 (pipeline 调用)

private:
    void pushLoop();  // 主循环: 阻塞等待 → MPP 编码 → RTMP 推流
    FrameBuffer<StreamTask> task_queue_;  // 线程安全任务队列

    // MPP 编码器 (从参考工程复用)
    std::unique_ptr<MppEncoder> encoder_;
    // FFmpeg avformat 输出
    AVFormatContext* fmt_ctx_ = nullptr;
};
```~~

=======
2026-08-05 更新:

```cpp
class StreamPusher {
public:
    bool initialize(const AppConfig& config);
    void start();
    void stop();
    bool pushTask(const StreamTask& task, int timeout_ms = 5000);  // 提交任务, 支持超时
    bool isRunning() const;

private:
    void pushLoop();                                 // 阻塞等待 → 读 MP4 → MPP 编码 → RTMP 推流
    bool pushFile(const StreamTask& task);
    bool initEncoder();
    bool initOutput();
    bool encodeAndWrite(const cv::Mat& frame, int64_t pts);

    AppConfig config_;
    std::unique_ptr<FrameBuffer<StreamTask>> task_queue_;  // ★ 使用 FrameBuffer<StreamTask>, 非裸队列
    std::thread push_thread_;
    std::unique_ptr<MppEncoder> encoder_;
    AVFormatContext* fmt_ctx_ = nullptr;
    AVStream* video_stream_ = nullptr;
    int64_t frame_index_ = 0;
};
```

### 4.8 Pipeline 模块 — `pipeline/pipeline.h`

~~```cpp
enum class PipelineState { WATCH, ALERT };

struct ChannelState {
    PipelineState state = PipelineState::WATCH;
    int64_t last_close_time_ms = 0;   // ALERT 下最后检测到 close 的时间戳
    int alert_count = 0;
};

class Pipeline {
public:
    bool initialize(CaptureManager* capture, InferenceEngine* inference,
                    Recorder* recorder, StreamPusher* pusher);
    void run();   // 主事件循环

private:
    void handleWatch(int channel, const InferResult& result);
    void handleAlert(int channel, const InferResult& result);
    void enterAlert(int channel, const InferResult& result);
    void exitAlert(int channel, const InferResult& result);

    CaptureManager* capture_;
    InferenceEngine* inference_;
    Recorder* recorder_;
    StreamPusher* stream_pusher_;

    ChannelState channel_states_[4];  // 4路独立状态
    std::atomic<bool> running_;
};
```~~

=======
2026-08-05 更新:

```cpp
enum class PipelineState { WATCH, ALERT };

class Pipeline {
public:
    bool initialize(const AppConfig& config);        // 内部创建所有子模块
    void start();
    void stop();
    void run();
    void printStats() const;

    // 测试接口
    int getAlertCount() const;
    PipelineState getState() const;
    const std::vector<std::string>& getAlertFiles() const;

private:
    void onInferResult(const InferResult& result);   // ★ 回调式, 非轮询
    void enterAlert();                               // 全局进入 (非 per-channel)
    void exitAlert();                                // 全局退出
    bool shouldExitAlert();                          // 所有通道无 close 超 hold_time
    cv::Mat composeGrid();                           // ★ RGA 4×640→540 tile → 1280×1080
    static cv::Mat blackTile(int size);

    AppConfig config_;

    // ★ 拥有所有子模块
    std::unique_ptr<CaptureManager> capture_;
    std::unique_ptr<InferenceEngine> inference_;
    std::unique_ptr<GyroReader> gyro_reader_;        // ★ 陀螺仪晃动检测
    std::unique_ptr<Recorder> recorder_;
    std::unique_ptr<StreamPusher> stream_pusher_;
    std::unique_ptr<FileSender> file_sender_;        // ★ TCP 文件传输

    // ★ 全局状态 (非 per-channel)
    PipelineState state_ = PipelineState::WATCH;
    int64_t last_close_time_ms_ = 0;
    int alert_count_ = 0;

    // 每路最新帧缓存 (640×640 带框 BGR), 用于 composeGrid()
    std::array<cv::Mat, 4> latest_frames_;
    std::array<bool, 4> frame_ready_;
};
```

---

## 5. 配置文件格式 — `default.config`

~~```ini
# ==================== 低功耗检测配置文件 ====================
# 注释以 # 开头, 空行忽略, key=value 格式

# ---- 摄像头 (支持 camera0 ~ camera15) ----
# 每路独立配置: camera{N}_{field} = {value}

# 采集模式 (★新增):
#   camera  - RTSP/RTMP/V4L2 实时摄像头 (StreamLoader)
#   file    - 本地 MP4 视频文件 (FileReader)

camera0_mode = camera          # ★ 采集模式
camera0_url = /dev/video0
camera0_width = 1920
camera0_height = 1080
camera0_fps = 25
camera0_codec = h264

camera1_mode = camera
camera1_url = rtsp://admin:pass@192.168.1.101:554/stream
camera2_url = rtsp://admin:pass@192.168.1.102:554/stream
camera3_url = rtsp://admin:pass@192.168.1.103:554/stream

# ★ 替代: 4 路 MP4 文件输入 (注释上方 camera 配置, 启用下方):
# camera0_mode = file
# camera0_url = assets/videos/channel0.mp4
# camera1_mode = file
# camera1_url = assets/videos/channel1.mp4
# camera2_mode = file
# camera2_url = assets/videos/channel2.mp4
# camera3_mode = file
# camera3_url = assets/videos/channel3.mp4

# ---- 模型 ----
model_path = models/person_detect.rknn
img_size = 640
conf_threshold = 0.4

# ---- 双模式策略 ----
watch_frame_skip = 10
alert_frame_skip = 1
proximity_area_ratio = 0.12
alert_hold_time_ms = 2000   # ms, ALERT 下无人靠近持续此时间后退出

# ---- 录像 ----
output_dir = clips
output_fps = 25
output_width = 1280
output_height = 720

# ---- 推流 ----
enable_rtmp = true
rtmp_url = rtmp://192.168.1.200/live/stream
stream_bitrate = 2000000

# ---- 行为分析 ----
behavior_approach_speed_thresh = 0.002

# ---- 系统 ----
npu_core_mask = 0
```~~

=======
2026-08-05 更新:

```ini
# ==================== 低功耗检测配置文件 ====================
# 注释以 # 开头, 空行忽略, key=value 格式
# 配置文件位于 config/ 目录下 (default.config, mp4.config, mp4_one.config)

# ---- 摄像头 (支持 camera0 ~ camera15) ----
# 采集模式:
#   camera  - RTSP/RTMP 编码流 (StreamLoader)
#   file    - 本地 MP4 视频文件 (FileReader)
#   mipi    - MIPI 摄像头 V4L2 raw 帧 (LocalCameraReader)
#   usb     - USB 摄像头 V4L2 raw 帧 (LocalCameraReader)

camera0_mode = camera
camera0_url = rtsp://admin:password@192.168.1.100:554/Streaming/Channels/101
camera0_width = 1920
camera0_height = 1080
camera0_fps = 25
camera0_codec = h264

# ---- V4L2 MIPI/USB 额外配置 ----
# camera{N}_pixel_format = nv12    # nv12 / yuyv / bgr24
# camera{N}_buffer_count = 4       # V4L2 MMAP 缓冲区数量
# camera{N}_set_format = true      # 是否主动 VIDIOC_S_FMT
# camera{N}_mirror = false         # 是否镜像
# camera{N}_rotation = 0           # 0 / 90 / 180 / 270
# camera{N}_mipi_fallback = false  # MIPI 节点失败后尝试候选节点
# camera{N}_fallback_nodes = /dev/video44,/dev/video53

# ---- 模型 ----
model_path = models/person_detect.rknn
img_size = 640
conf_threshold = 0.4
nms_threshold = 0.45

# ---- 双模式策略 ----
watch_frame_skip = 10
alert_frame_skip = 5               # 默认 5 (非 1), ALERT 下可跳帧省算力
proximity_area_ratio = 0.12
alert_hold_time_ms = 2000

# ---- 跟踪器参数 ----
tracker_max_age = 5
tracker_min_hits = 2

# ---- 录像 ----
output_dir = clips
output_fps = 25
output_width = 1280
output_height = 1080               # 2×2 合成高度 (非 720)

# ---- 推流 ----
enable_rtmp = true
rtmp_url = rtmp://192.168.1.200/live/stream
stream_bitrate = 2000000

# ---- TCP 文件传输 ----
enable_file_sender = false
file_sender_port = 19100

# ---- 行为分析 ----
behavior_approach_speed_thresh = 0.002

# ---- 六轴传感器 (陀螺仪晃动检测) ----
gyro_enabled = false
gyro_shake_threshold = 15.0
gyro_shake_confirm_ms = 200
gyro_shake_quiet_ms = 2000

# ---- 系统 ----
npu_core_mask = 0
headless = true
frame_buffer_size = 4
```

---

## 6. 实施步骤（按依赖顺序）

### Phase 1: 项目骨架 ✅ 已完成

- [x] 1.1 创建 `low_power_detection/src/` 目录结构
- [x] 1.2 从参考工程复制 `utils/memory_pool.hpp`, `utils/thread_pool.hpp`, `utils/performance.h`
- [x] 1.3 实现 `utils/logger.h` (带时间戳、级别、线程 ID)
- [x] 1.4 实现 `utils/frame_buffer.h` (线程安全有界阻塞队列)
- [x] 1.5 实现 `utils/types.h` (公共数据结构)
- [x] 1.6 实现 `config/app_config.h/cpp` (支持 CaptureMode + camera{N}_mode)
- [x] 1.7 编写 `CMakeLists.txt` (src/ 路径, 完整链接配置)
- [x] 1.8 编写 `main.cpp` (命令行解析、信号处理、Pipeline 组装)
- [x] 1.9 实现 `capture/file_reader.h` ★ (MP4 文件采集器)
- [x] 1.10 实现 `pipeline/pipeline.cpp` ★ (完整 WATCH/ALERT 状态机)
- [x] 1.11 所有模块头文件接口定义完成
- [x] 1.12 编写 `default.config` (含 camera/file 双模式示例)

### Phase 2: 采集解码模块 ✅ 已完成 (2026-07-26)

- [x] 2.1 实现 `capture/stream_loader.cpp` (FFmpeg 解封装 + MPP 硬解码 + RGA YUV→BGR)
- [x] 2.2 实现 `capture/file_reader.cpp` (OpenCV VideoCapture 读取 MP4, 支持循环)
- [x] 2.3 实现 `capture/capture_manager.cpp` (按 mode 分发, 管理多路采集 + 分配 FrameBuffer)
- [x] 2.4 实现 `utils/mpp_decoder.cpp` (MPP 硬件解码器, 回调输出 NV12 → RGA→BGR)
- [x] 2.5 新增 `utils/dma_alloc.cpp` — DMA32 堆内存分配器 (从参考工程复用)
- [x] 2.6 新增 `utils/rga_helper.cpp` — RGA 硬件加速封装 (imresize/imcvtcolor, CPU fallback)

### Phase 3: 推理模块 ✅ 已完成 (2026-07-26)

- [x] 3.1 实现 `inference/rknn_detector.cpp` (RGA 预处理 640×640 RGB + rknn_run + YOLOv8 NMS)
- [x] 3.2 实现 `inference/tracker.cpp` (IoU 贪心匹配多目标跟踪)
- [x] 3.3 实现 `inference/inference_engine.cpp` (轮询 4 路 FrameBuffer, 编排检测→跟踪→分析→画框)
- [x] 3.4 实现 `analysis/proximity.cpp` (面积占比 + 线性回归靠近速度, 30 帧滑动窗口)
- [x] 3.5 实现 `analysis/behavior.cpp` (6 种行为分类: approaching/departing/close/stationary/lingering/detected)

### Phase 4: 录像模块 ✅ 已完成 (2026-07-26)

- [x] 4.1 实现 `recording/recorder.cpp` (MPP H.264 硬编码 + FFmpeg MP4 mux, 1280×1080)
- [x] 4.2 Recorder 接口升级: 从多通道独立录制 → 单路 2×2 合成录制

### Phase 5: 推流模块 ✅ 已完成 (2026-07-26)

- [x] 5.1 实现 `utils/mpp_encoder.cpp` (MPP H.264 编码, RGA BGR→YUV420P, CPU fallback)
- [x] 5.2 实现 `streaming/stream_pusher.cpp` (阻塞等待 → 读取 MP4 → FFmpeg RTMP 推流)

### Phase 6: 管道集成 ✅ 已完成 (2026-07-26)

- [x] 6.1 实现 `pipeline/pipeline.cpp` (全局 ALERT 状态机 + RGA 2×2 合成 1280×1080)
- [x] 6.2 Pipeline 升级: 4 路独立状态 → 全局状态, 新增 composeGrid() (RGA 4×640→540 tile)
- [x] 6.3 完善 `main.cpp` (命令行参数, 信号处理, Pipeline 组装)
- [x] 6.4 编写所有子目录 README.md (9 个文档, 覆盖全部模块)

### Phase 7: 优化与联调 [进行中]

~~- [x] 7.0 RK3588 板端编译通过 (2026-08-04)~~
~~- [ ] 7.1 端到端集成测试: 4 路 FILE 模式 → 推理 → ALERT → 2×2 1280×1080 MP4~~
~~- [ ] 7.2 性能基准测试 (PerformanceMonitor 各阶段耗时)~~
~~- [ ] 7.3 异常处理完善 (网络断开重连, 解码错误恢复)~~
~~- [ ] 7.4 USB 摄像头: `camera0_rotation = 270` 导致最终 MP4 画面左旋 90° (人朝上变朝左)~~
~~- [ ] 7.5 ALERT 状态下 MPP 编码阻塞推理线程导致 FrameBuffer push 超时~~
~~- [ ] 7.6 `frame_buffer_size = 4` 配置项未生效 — CaptureManager 用 `fps` 代替 `config.frame_buffer_size`~~

=======
2026-08-05 更新:

- [x] 7.0 RK3588 板端编译通过 (2026-08-04)
- [x] 7.1 端到端集成测试: 4 路 FILE 模式 → 推理 → ALERT → 2×2 1280×1080 MP4 (已验证通过)
- [x] 7.2 性能基准测试: StatsCollector 全局性能统计已实现 (采集/推理/录制延迟)
- [ ] 7.3 异常处理完善 (网络断开重连, 解码错误恢复)
- [x] 7.4 USB 摄像头旋转: 根因已定位 — `run.sh:112` 中 `camera0_rotation = 270` 应改为 `0`
- [x] 7.5 ALERT push 超时: 已修复 — recorder 改为异步编码队列 + 独立编码线程
- [x] 7.6 frame_buffer_size 无效: 已修复 — 现在正确使用 `config.frame_buffer_size`
- [x] 7.7 跳帧实现: ALERT 下支持 frame_skip, 非推理帧调用 `drawBoxesOnly()` 复用检测框
- [x] 7.8 StatsCollector: 实现 enterAlert/Watch 状态记录, 各阶段延迟统计, 日志持久化
- [x] 7.9 hold_time 修复: 之前使用绝对时间戳可能有溢出/重置问题
- [x] 7.10 tracker 立即重置: NPU 检测到零人时 tracker/proximity 立即 reset, 不受 max_age 影响

### 7.x 已知问题详细分析 (2026-08-04)

#### 问题 A: USB 摄像头画面左旋 90°

**现象**: `run.sh --usb` 生成的最终 MP4 中，人应该朝上但变成了朝左。

**根因**: `run.sh:112` 生成的配置 `camera0_rotation = 270` 在 `rga_convert.cpp:128 applyBgrTransform()` 中执行了 90° 逆时针旋转:
- RGA 硬件路径: `IM_HAL_TRANSFORM_FLIP_V | IM_HAL_TRANSFORM_ROT_270`
- OpenCV 回退: `cv::flip(垂直翻转) + cv::ROTATE_90_COUNTERCLOCKWISE`

USB 摄像头原生输出方向正常时，270° 旋转把正向画面转成了左向。

**调用链**:
```
LocalCameraReader::runLoop()                          [local_camera_reader.cpp:109]
  → convertCapturedFrameToBgr()  YUYV → BGR           [rga_convert.cpp:107]
  → applyBgrTransform(&bgr, mirror=true, rotation=270) [rga_convert.cpp:128]
```

**修复**: `run.sh:112` → `camera0_rotation = 0` (或根据实际摄像头安装角度调整)

**影响文件**: `run.sh:112`, `src/capture/rga_convert.cpp:80-103`

---

#### 问题 B: ALERT 状态下 push 超时

**现象**: 进入 ALERT 后 ~400ms 即出现 `[LocalCameraReader] ch0 push 超时`，持续刷屏。

**根因**: `Pipeline::onInferResult()` 在 ALERT 状态下**同步调用** `recorder_->write()`，
MPP 硬件编码 (RGA BGR→YUV + encode_put_frame + 轮询最多 50ms) 阻塞了推理线程，
导致推理线程无法及时从 FrameBuffer 消费帧，采集线程 push 失败。

**阻塞链**:
```
推理线程 (唯一消费者):
  processFrame() → onInferResult()
    → composeGrid()           // RGA resize
    → recorder_->write()      // 同步阻塞! MPP 编码 [mpp_encoder.cpp:249]
      → RGA BGR→YUV420P (DMA)
      → mpi_->encode_put_frame()
      → poll encode_get_packet (最多 50ms)
```

**时间线** (从日志还原):
```
+0ms    进入 ALERT, recorder_->start() 初始化 MPP + FFmpeg
+9ms    MPP 初始化完成
+437ms  第 1 次 push 超时 (buffer 已满, 等了 100ms 无人取)
+500ms  第 2 次 push 超时
...持续每 100-500ms 一次
```

**修复方向**:
1. **异步化编码**: `recorder_->write()` 放入独立线程，推理线程只 push 合成帧到编码队列
2. **增大 buffer**: 当前实际 25 帧 (用 fps=25)，但 `frame_buffer_size=4` 太小未生效

**影响文件**: `src/pipeline/pipeline.cpp:149-153`, `src/utils/mpp_encoder.cpp:249-327`

---

#### 问题 C: frame_buffer_size 配置无效

**现象**: 配置文件 `frame_buffer_size = 4`，但实际 FrameBuffer 容量是 `cam_cfg.fps = 25`。

**根因**: `capture_manager.cpp:45`:
```cpp
int buf_size = (cam_cfg.fps > 0) ? cam_cfg.fps : 30;  // 用 fps 而非 config.frame_buffer_size
```
应使用 `config.frame_buffer_size`。

**影响文件**: `src/capture/capture_manager.cpp:45`

---

## 7. Python → C++ 迁移对照表

| Python 模块/文件 | C++ 对应 | 说明 |
|-----------------|---------|------|
| `config.py` | `src/config/app_config.h/cpp` | 读取 .config, 支持 CaptureMode |
| `video_pipeline.py:SmartPipeline` | `src/pipeline/pipeline.h/cpp` | 状态机 (✅ 已实现) |
| `modules/detector.py:PersonDetector` | `src/inference/rknn_detector.h/cpp` | 检测 → RKNN NPU 推理 |
| `modules/detector.py:Track` | `src/utils/types.h:Track` | 跟踪数据结构 |
| `modules/proximity.py` | `src/analysis/proximity.h/cpp` | 靠近判断 (面积比) |
| `modules/behavior.py` | `src/analysis/behavior.h/cpp` | 行为分析 (启发式) |
| `modules/recorder.py:ClipRecorder` | `src/recording/recorder.h/cpp` | MP4 录制 |
| 无 (Python 无推流) | `src/streaming/stream_pusher.h/cpp` | RTMP/RTSP 推流 |
| 无 (Python 单线程) | `src/utils/frame_buffer.h` | 线程安全缓冲队列 |
| 无 (Python 无硬解码) | `src/capture/stream_loader.h/cpp` | FFmpeg + MPP 解码 (CAMERA) |
| 无 (Python 用 cv2.VideoCapture) | `src/capture/file_reader.h/cpp` ★ | OpenCV 读 MP4 (FILE) |
| 参考工程 `main.cpp` | `main.cpp` | 组装启动 |

### Python 逻辑 → C++ 映射要点

1. **检测 + 跟踪**: Python 用 `ultralytics.YOLO.track()`, C++ 用 RKNN NPU 推理 + 手动 ByteTrack
2. **靠近判断**: 逻辑完全一致 (面积占比 > 阈值), 从 Python 直接翻译
3. **行为分析**: 启发式规则 (滑动窗口 + 线性回归斜率), 从 Python 直接翻译
4. **录像**: Python 用 `cv2.VideoWriter`, C++ 同样可用 OpenCV 或 FFmpeg mux
5. **状态机**: 逻辑完全一致, 翻译即可

---

## 8. 关键技术决策

| 决策 | 选择 | 理由 |
|------|------|------|
| 解码 | MPP 硬件解码 | RK3588 硬解 4 路 1080p H264 低功耗 |
| 推理 | RKNN NPU | RK3588 三核 NPU, 人均可用 |
| 颜色转换 | RGA (硬件) | 比 OpenCV 快 3-5 倍 |
| 编码 | MPP 硬件编码 | RK3588 硬编 H264 推流 |
| 帧队列 | 有界阻塞队列 | 防止内存膨胀, 天然背压 |
| 线程模型 | 采集多线程 + 推理单线程 + 推流单线程 | 简单可控, 后续可按需拆分 |
| 配置 | .config 文件 + 单例 | 无需重新编译即可改配置 |
~~| 录像格式 | MP4 (OpenCV VideoWriter) | 简单可靠, 无额外依赖 |~~

=======
2026-08-05 更新:
| 录像格式 | MP4 (MPP H.264 硬编码 + FFmpeg mux) | 硬件编码低延迟, 异步编码队列不阻塞推理 |
| 推流协议 | RTMP (FFmpeg mux + MPP 编码) | 兼容主流流媒体服务器 |

---

## 9. 依赖清单

| 库 | 用途 | 来源 |
|----|------|------|
| librknnrt.so | NPU 推理运行时 | Rockchip SDK |
| librockchip_mpp.so | 硬件编解码 | Rockchip SDK |
| librga.so | 硬件图像处理 (resize/cvtcolor) | Rockchip SDK |
| ffmpeg-lite (avcodec/avformat/avutil) | 解封装 RTSP/RTMP | 参考工程 |
| OpenCV 4.x | 图像处理, VideoWriter | 参考工程 |
| pthread | 线程 | 系统库 |
| C++17 STL | thread, mutex, condition_variable, atomic | 系统库 |

---

## 10. 构建说明 (CMakeLists.txt 要点)

- 设置 C++17, 链接 pthread
- 通过 `CMAKE_PREFIX_PATH` 或环境变量指定 RKNN/MPP/RGA/FFmpeg/OpenCV 路径
- 自动检测 `third_party/` 下的预编译库
- 支持交叉编译 (aarch64-linux-gnu-g++)
- Release 编译: `-O2 -DNDEBUG`
