# `src/sensors/` — 传感器模块

六轴陀螺仪读取 + 车身晃动检测。通过 Linux input 子系统读取角速度数据，基于三轴合成幅值 + 时间窗口去抖判定晃动状态。

## 文件

| 文件 | 说明 |
|------|------|
| [gyro_reader.h](gyro_reader.h) | 陀螺仪读取器 — 设备扫描 + 校准 + 晃动检测 |
| [gyro_reader.cpp](gyro_reader.cpp) | 读取循环实现: input 事件解析 → 晃动状态机 |

## 传感器支持

| 传感器 | 接口 | 设备节点 |
|--------|------|---------|
| SH3001 | Linux input 子系统 (name="gyro") | `/dev/input/eventX` (自动扫描) |
| L3G4200D | Linux input 子系统 (name="gyro") | `/dev/input/eventX` (自动扫描) |

参考: [docs/six_axsis/](../../docs/six_axsis/) (正点原子 gyroApp.c 示例)

## GyroReader 架构

```
┌──────────────────────────────────────────────────┐
│                  GyroReader                       │
│                                                   │
│  初始化:                                          │
│    ├── findGyroDevice()                           │
│    │     └── 扫描 /dev/input/event*               │
│    │         搜索 name="gyro" 的设备               │
│    ├── calibrate()                                │
│    │     └── 读取 /sys/class/sensor_class/        │
│    │         gyro_calibration → 偏移值 (x, y, z)  │
│    └── 打开 /dev/gyrosensor (misc 控制)           │
│                                                   │
│  readLoop() (~20Hz):                              │
│    ├── read input_event (EV_ABS / EV_SYN)         │
│    ├── 校准: raw -= offset → scale → °/s          │
│    ├── magnitude = sqrt(gx² + gy² + gz²)          │
│    └── updateShakingState(magnitude)              │
│                                                   │
│  updateShakingState():                            │
│    ┌──────────────────────────────────────┐       │
│    │        ┌──────────────┐              │       │
│    │        │   IDLE       │              │       │
│    │        │ shaking=false│              │       │
│    │        └──┬────────┬──┘              │       │
│    │  mag>thresh │        │ mag<thresh     │       │
│    │  confirm_ms  │        │ quiet_ms       │       │
│    │           ┌──▼────────▼──┐           │       │
│    │           │   SHAKING    │           │       │
│    │           │ shaking=true │           │       │
│    │           └──────────────┘           │       │
│    └──────────────────────────────────────┘       │
└──────────────────────────────────────────────────┘
```

## 晃动检测状态机

```
IDLE (shaking=false)
  │  角速度幅值 > shake_threshold 且持续 > shake_confirm_ms
  ▼
SHAKING (shaking=true, 触发 ALERT)
  │  角速度幅值 < shake_threshold 且持续 > shake_quiet_ms
  ▼
IDLE (可能的 ALERT 退出条件)
```

- **去抖**: 短时抖动不会触发，必须持续超过 `shake_confirm_ms`
- **维持**: 晃动停止后保持 shaking 状态 `shake_quiet_ms`，防止间歇性误判

## 接口

```cpp
GyroReader gyro;

// 初始化
GyroReader::Config cfg;
cfg.enabled = true;
cfg.shake_threshold_dps = 15.0f;  // 角速度阈值 (°/s)
cfg.shake_confirm_ms = 200;       // 晃动确认时间
cfg.shake_quiet_ms = 2000;        // 晃动停止确认时间
gyro.initialize(cfg);

// 启动后台读取
gyro.start();

// Pipeline 中轮询 (lock-free)
if (gyro.isShaking()) {
    // 触发 ALERT
}

// 获取当前角速度
float gx, gy, gz;
gyro.getAngularVelocity(gx, gy, gz);

gyro.stop();
```

## 校准

从 sysfs 读取出厂校准偏移:

```
/sys/class/sensor_class/gyro_calibration → "x_offset,y_offset,z_offset"
```

读取循环中对每个采样点减去偏移后再转换为 °/s。

## 配置

```ini
gyro_enabled = true
gyro_shake_threshold = 15.0        # 角速度阈值 (°/s)
gyro_shake_confirm_ms = 200        # 晃动确认时间 (ms)
gyro_shake_quiet_ms = 2000         # 晃动停止确认时间 (ms)
gyro_device =                      # 手动指定设备 (空=自动扫描)
gyro_misc_device = /dev/gyrosensor
gyro_calib_sysfs = /sys/class/sensor_class/gyro_calibration
```
