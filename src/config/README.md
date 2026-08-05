# `src/config/` — 配置模块

全局配置单例，从 `.config` 文件加载所有参数。支持 4 种采集模式、3 核 NPU 并行推理、陀螺仪晃动检测等。

## 文件

| 文件 | 说明 |
|------|------|
| [app_config.h](app_config.h) | 配置单例类 + 数据结构定义 (7 大类配置) |
| [app_config.cpp](app_config.cpp) | `.config` 文件解析实现 (key=value 解析器) |

## AppConfig 核心结构

```
AppConfig (单例)
 ├── CameraConfig[]              # 摄像头/文件配置 (0~15 路)
 │    ├── mode                  # CAMERA | FILE_MP4 | MIPI_CAMERA | USB_CAMERA
 │    ├── url                   # 采集源地址
 │    ├── width/height/fps      # 分辨率和帧率
 │    ├── codec                 # CAMERA 模式编码格式 (h264/h265)
 │    ├── pixel_format          # V4L2 模式像素格式 (nv12/yuyv/bgr24)
 │    ├── buffer_count          # V4L2 MMAP 缓冲区数量
 │    ├── mirror / rotation     # 镜像/旋转 (V4L2 模式)
 │    └── fallback_nodes        # MIPI 候选 /dev/videoX 列表
 │
 ├── model_path                 # .rknn 模型文件路径
 ├── img_size = 640             # 模型输入尺寸
 ├── conf_threshold = 0.4       # 检测置信度阈值
 ├── nms_threshold = 0.45       # NMS IoU 阈值
 │
 ├── watch_frame_skip = 10      # WATCH 模式跳帧数
 ├── alert_frame_skip = 1       # ALERT 模式跳帧数
 ├── proximity_area_ratio = 0.12 # 靠近判定面积阈值
 ├── alert_hold_time_ms = 2000  # ALERT→WATCH 防抖时间
 │
 ├── output_dir = "clips"       # 录像保存目录
 ├── output_fps = 25            # 录像帧率
 ├── output_width = 1280        # 合成输出宽度 (2×2 tile 640×540)
 ├── output_height = 1080       # 合成输出高度
 │
 ├── rtmp_url                   # RTMP 推流地址
 ├── rtsp_url                   # RTSP 推流地址 (可选)
 ├── stream_bitrate = 2000000   # 推流/录像码率
 ├── enable_rtmp = true         # 是否启用 RTMP 推流
 ├── enable_rtsp = false        # 是否启用 RTSP 推流
 │
 ├── enable_file_sender = false # 是否启用 TCP 文件传输
 ├── file_sender_port = 19100   # TCP 监听端口
 │
 ├── behavior_approach_speed_thresh = 0.002  # 靠近速度阈值
 │
 ├── gyro_enabled = false       # 是否启用陀螺仪
 ├── gyro_shake_threshold = 15.0 # 晃动角速度阈值 (°/s)
 ├── gyro_shake_confirm_ms = 200 # 晃动确认时间 (ms)
 ├── gyro_shake_quiet_ms = 2000  # 晃动停止确认时间 (ms)
 ├── gyro_device                # 手动指定设备路径 (空=自动扫描)
 ├── gyro_misc_device = "/dev/gyrosensor"
 ├── gyro_calib_sysfs = "/sys/class/sensor_class/gyro_calibration"
 │
 ├── npu_core_mask = 0          # NPU 核心: 0=auto (3核并行), 1~3=指定核心
 ├── headless = true            # 无头模式 (无 GUI 显示)
 └── frame_buffer_size = 4      # 每路缓存帧数
```

## 采集模式 (CaptureMode)

| 枚举值 | 配置字符串 | 实现类 | 说明 |
|--------|-----------|--------|------|
| `CAMERA` | `camera` / `rtsp` / `rtmp` | `StreamLoader` | RTSP/RTMP 编码流, MPP 硬解码 |
| `FILE_MP4` | `file` / `mp4` / `file_mp4` | `FileReader` | 本地 MP4 文件, OpenCV 软解码 |
| `MIPI_CAMERA` | `mipi` / `mipi_camera` | `LocalCameraReader` | MIPI 摄像头 V4L2 raw 帧 |
| `USB_CAMERA` | `usb` / `usb_camera` | `LocalCameraReader` | USB 摄像头 V4L2 raw 帧 |

## 配置文件格式

参考项目根目录 [default.config](../../config/default.config)，`key=value` 格式：

```ini
# 采集模式示例
camera0_mode = file
camera0_url = assets/videos/ch0.mp4

camera1_mode = mipi
camera1_url = /dev/video44
camera1_pixel_format = nv12
camera1_mirror = true

camera2_mode = usb
camera2_url = /dev/video81
camera2_pixel_format = yuyv

# 模型
model_path = models/person_detect.rknn
img_size = 640

# 策略
watch_frame_skip = 10
proximity_area_ratio = 0.12
alert_hold_time_ms = 2000

# 推流与文件传输
enable_rtmp = true
rtmp_url = rtmp://192.168.1.200/live/stream
enable_file_sender = true
file_sender_port = 19100

# 陀螺仪
gyro_enabled = true
gyro_shake_threshold = 15.0
```

## 使用方式

```cpp
auto& config = AppConfig::getInstance();
config.load("my.config");
int n = config.cameraCount();       // 获取通道数
float thresh = config.proximity_area_ratio;
bool gyro_on = config.gyro_enabled;
```
