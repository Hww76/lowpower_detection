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
 │    ├── CaptureManager      → 4 路采集
 │    ├── InferenceEngine     → NPU 推理 + 分析
 │    ├── Recorder            → MP4 录像 (MPP+FFmpeg)
 │    └── StreamPusher        → RTMP 推流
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

### 相关文件

- [config/](config/) — 配置加载
- [capture/](capture/) — 多路采集
- [inference/](inference/) — NPU 推理 + 跟踪
- [analysis/](analysis/) — 靠近判断 + 行为分析
- [recording/](recording/) — MP4 录像
- [streaming/](streaming/) — RTMP 推流
- [pipeline/](pipeline/) — 状态机 + 2×2 合成
- [utils/](utils/) — 公共基础设施
