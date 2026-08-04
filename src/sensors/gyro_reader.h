/**
 * @file gyro_reader.h
 * @brief 六轴陀螺仪读取器 — 晃动检测
 *
 * 通过 Linux input 子系统读取陀螺仪角速度数据,
 * 基于三轴角速度幅值判定车身是否正在晃动。
 *
 * 传感器: SH3001 / L3G4200D (兼容 input 子系统 "gyro" 设备)
 * 设备节点: /dev/input/eventX (自动扫描)
 * 控制节点: /dev/gyrosensor (misc 设备, 启停用)
 * 校准节点: /sys/class/sensor_class/gyro_calibration
 *
 * 参考: docs/six_axsis/gyroApp.c (正点原子示例)
 */

#ifndef LOW_POWER_GYRO_READER_H
#define LOW_POWER_GYRO_READER_H

#include <string>
#include <thread>
#include <atomic>
#include <mutex>

namespace lpd {

class GyroReader {
public:
    struct Config {
        bool enabled = false;               // 是否启用陀螺仪
        float shake_threshold_dps = 15.0f;  // 晃动角速度阈值 (°/s)
        int shake_confirm_ms = 200;          // 晃动确认时间 (持续超过阈值多久确认, ms)
        int shake_quiet_ms = 2000;           // 晃动停止确认时间 (低于阈值多久认为结束, ms)
        std::string gyro_device;            // 手动指定 input 设备路径 (空=自动扫描)
        std::string misc_device = "/dev/gyrosensor";      // misc 控制设备
        std::string calib_sysfs = "/sys/class/sensor_class/gyro_calibration";  // 校准 sysfs
    };

    GyroReader();
    ~GyroReader();

    GyroReader(const GyroReader&) = delete;
    GyroReader& operator=(const GyroReader&) = delete;

    /// 初始化: 扫描设备、校准、配置传感器
    bool initialize(const Config& config);

    /// 启动后台读取线程
    void start();

    /// 停止后台线程
    void stop();

    /// 当前是否正在晃动 (线程安全)
    bool isShaking() const { return shaking_.load(std::memory_order_acquire); }

    /// 获取当前角速度 (°/s), 线程安全
    void getAngularVelocity(float& gx, float& gy, float& gz) const;

    /// 是否已启用
    bool isEnabled() const { return enabled_; }

private:
    /// 后台读取循环
    void readLoop();

    /// 扫描 /dev/input/event* 找到 name="gyro" 的设备
    bool findGyroDevice();

    /// 执行陀螺仪校准
    bool calibrate();

    /// 计算晃动状态 (基于角速度幅值 + 时间窗口)
    void updateShakingState(float magnitude_dps);

    // ---- 配置 ----
    Config config_;
    bool enabled_ = false;

    // ---- 设备 ----
    int input_fd_ = -1;      // /dev/input/eventX
    int misc_fd_ = -1;       // /dev/gyrosensor
    std::string device_path_;

    // ---- 校准偏移 ----
    int calib_offset_x_ = 0;
    int calib_offset_y_ = 0;
    int calib_offset_z_ = 0;
    float scale_ = 16.384f;  // 32768 / 2000,  ±2000dps 量程

    // ---- 角速度数据 (°/s) ----
    mutable std::mutex data_mutex_;
    float gyro_x_ = 0.0f;
    float gyro_y_ = 0.0f;
    float gyro_z_ = 0.0f;

    // ---- 晃动状态 ----
    std::atomic<bool> shaking_{false};
    int64_t shake_start_time_ms_ = 0;   // 晃动开始时间
    int64_t shake_end_time_ms_ = 0;     // 晃动结束时间

    // ---- 线程 ----
    std::thread read_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_flag_{false};
};

} // namespace lpd

#endif // LOW_POWER_GYRO_READER_H
