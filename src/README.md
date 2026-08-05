# `src/` — 程序入口

## `main.cpp`

低功耗智能检测系统的程序入口，负责启动全管线。

### 启动流程

```
main()
 ├── printBanner()                           # 打印 banner
 ├── signal(SIGINT/SIGTERM)                  # 注册退出信号处理
 ├── 解析命令行参数 (-c/--config)             # 指定配置文件路径
 ├── AppConfig::getInstance().load()          # 加载 .config 配置
 ├── Pipeline::initialize(config)             # 创建子模块 + 注册回调
 │    ├── CaptureManager      → 4 路采集 (RTSP/MIPI/USB/MP4)
 │    ├── InferenceEngine     → 3 核 NPU 并行推理 + 分析
 │    ├── GyroReader          → 陀螺仪晃动检测 (可选)
 │    ├── Recorder            → MP4 录像 (MPP+FFmpeg)
 │    ├── StreamPusher        → RTMP 推流
 │    └── FileSender          → TCP 文件发送 (可选)
 ├── Pipeline::start()                       # 启动所有子线程
 ├── while (!quit) sleep(200ms)              # 等待 Ctrl+C
 ├── Pipeline::stop()                        # 优雅停止
 └── Pipeline::printStats()                  # 打印统计
```

### 用法

```bash
./low_power_detection                           # 默认 default.config
./low_power_detection -c my.config              # 指定配置
```

### 环境变量

| 变量 | 作用 |
|------|------|
| `LPD_CONFIG` | 配置文件路径 (命令行 `-c` 优先生效) |
| `LPD_LOG_LEVEL` | 日志级别: 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR |

### ALERT 触发源

| 触发源 | 检测方式 | 模块 |
|--------|---------|------|
| 人体靠近 | BBox 面积占比 > `proximity_area_ratio` | InferenceEngine → ProximityMonitor |
| 车身晃动 | 陀螺仪三轴角速度幅值 > 阈值 | GyroReader |

两个触发源通过 OR 逻辑联动：任一触发即进入 ALERT，两者都消失且超过 `alert_hold_time_ms` 才退出。

### 相关文件

- [config/](config/) — 配置加载 (7 类配置项)
- [capture/](capture/) — 多路采集 (RTSP/MIPI/USB/MP4 四种模式)
- [inference/](inference/) — 3 核 NPU 并行推理 + 跟踪
- [sensors/](sensors/) — 陀螺仪读取 + 晃动检测
- [analysis/](analysis/) — 靠近判断 + 行为分析
- [recording/](recording/) — MP4 录像 (MPP 硬编码)
- [streaming/](streaming/) — RTMP 推流 + TCP 文件发送
- [pipeline/](pipeline/) — 全局状态机 + 2×2 合成
- [utils/](utils/) — 公共基础设施 (DMA/RGA/MPP/FrameBuffer/ThreadPool)
