# `src/config/` — 配置模块

全局配置单例，从 `.config` 文件加载所有参数。

## 文件

| 文件 | 说明 |
|------|------|
| [app_config.h](app_config.h) | 配置单例类 + 数据结构定义 |
| [app_config.cpp](app_config.cpp) | `.config` 文件解析实现 |

## AppConfig 核心结构

```
AppConfig (单例)
 ├── CameraConfig[]           # 摄像头/文件配置 (0~15 路)
 │    ├── mode               # CAMERA (RTSP/V4L2) | FILE_MP4 (本地文件)
 │    ├── url                # 采集源地址
 │    ├── width/height/fps   # 分辨率和帧率
 │    └── codec              # 编码格式 (h264/h265)
 │
 ├── model_path              # .rknn 模型文件路径
 ├── img_size = 640          # 模型输入尺寸
 ├── conf_threshold = 0.4    # 检测置信度阈值
 ├── nms_threshold = 0.45    # NMS IoU 阈值
 │
 ├── watch_frame_skip = 10   # WATCH 模式跳帧数
 ├── alert_frame_skip = 1    # ALERT 模式跳帧数
 ├── proximity_area_ratio = 0.12  # 靠近判定面积阈值
 ├── alert_hold_time_ms = 2000    # ALERT→WATCH 防抖时间
 │
 ├── output_dir = "clips"    # 录像保存目录
 ├── output_fps = 25         # 录像帧率
 ├── output_width = 1280     # 合成输出宽度 (2×2 tile 640×540)
 ├── output_height = 1080    # 合成输出高度
 │
 ├── rtmp_url                # RTMP 推流地址
 ├── stream_bitrate = 2000000  # 推流/录像码率
 ├── enable_rtmp = true      # 是否启用 RTMP 推流
 │
 ├── npu_core_mask = 0       # NPU 核心: 0=auto, 1~3=指定核心
 └── frame_buffer_size = 4   # 每路缓存帧数
```

## 配置文件格式

参考项目根目录 [default.config](../../default.config)，`key=value` 格式：

```ini
camera0_mode = file
camera0_url = assets/videos/ch0.mp4

model_path = models/person_detect.rknn
img_size = 640

watch_frame_skip = 10
proximity_area_ratio = 0.12
alert_hold_time_ms = 2000
```

## 使用方式

```cpp
auto& config = AppConfig::getInstance();
config.load("my.config");
int n = config.cameraCount();       // 获取通道数
float thresh = config.proximity_area_ratio;
```
