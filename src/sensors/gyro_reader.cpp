/**
 * @file gyro_reader.cpp
 * @brief 陀螺仪读取器实现 — Linux input 子系统 + 晃动检测
 *
 * 数据流:
 *   /dev/input/eventX → input_event (ABS_RX/RY/RZ) → 校准偏移 → °/s →
 *   三轴幅值 → 时间窗口去抖 → isShaking()
 *
 * 参考: docs/six_axsis/gyroApp.c
 */

#include "sensors/gyro_reader.h"
#include "utils/logger.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <chrono>
#include <algorithm>

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <linux/input.h>

namespace lpd {

// ---- ioctl 定义 (与驱动一致) ----
#define GYRO_IOCTL_BASE        77
#define GYRO_IOCTL_SET_ENABLE  _IOW(GYRO_IOCTL_BASE, 2, int)
#define SENSOR_ON              1
#define SENSOR_OFF             0

// ================================================================
// 构造 / 析构
// ================================================================

GyroReader::GyroReader() = default;

GyroReader::~GyroReader() {
    stop();
}

// ================================================================
// 初始化
// ================================================================

bool GyroReader::initialize(const Config& config) {
    config_ = config;

    if (!config_.enabled) {
        LOG_INFO("[GyroReader] 陀螺仪未启用");
        return true;  // 非错误，只是禁用
    }

    // 1. 查找 gyro 设备
    if (!findGyroDevice()) {
        LOG_ERROR("[GyroReader] 未找到陀螺仪设备 (name=\"gyro\")");
        return false;
    }

    // 2. 打开 misc 控制设备
    misc_fd_ = open(config_.misc_device.c_str(), O_RDWR);
    if (misc_fd_ < 0) {
        LOG_ERROR("[GyroReader] 打开 %s 失败", config_.misc_device.c_str());
        close(input_fd_);
        input_fd_ = -1;
        return false;
    }

    // 3. 校准
    if (!calibrate()) {
        LOG_WARN("[GyroReader] 校准失败，使用零偏移");
        calib_offset_x_ = calib_offset_y_ = calib_offset_z_ = 0;
    }

    enabled_ = true;
    LOG_INFO("[GyroReader] 初始化完成 (device=%s, threshold=%.1f°/s, "
             "confirm=%dms, quiet=%dms)",
             device_path_.c_str(), config_.shake_threshold_dps,
             config_.shake_confirm_ms, config_.shake_quiet_ms);
    return true;
}

// ================================================================
// 启停
// ================================================================

void GyroReader::start() {
    if (!enabled_) return;

    // 启动传感器上报
    int flag = SENSOR_ON;
    if (ioctl(misc_fd_, GYRO_IOCTL_SET_ENABLE, &flag) < 0) {
        LOG_ERROR("[GyroReader] 启动传感器失败");
        return;
    }

    stop_flag_.store(false);
    running_.store(true);
    read_thread_ = std::thread(&GyroReader::readLoop, this);
    LOG_INFO("[GyroReader] 读取线程已启动");
}

void GyroReader::stop() {
    if (!enabled_) return;

    stop_flag_.store(true);
    running_.store(false);

    if (read_thread_.joinable()) {
        read_thread_.join();
    }

    // 停止传感器上报
    if (misc_fd_ >= 0) {
        int flag = SENSOR_OFF;
        ioctl(misc_fd_, GYRO_IOCTL_SET_ENABLE, &flag);
    }

    LOG_INFO("[GyroReader] 已停止");
}

// ================================================================
// 设备扫描
// ================================================================

bool GyroReader::findGyroDevice() {
    // 手动指定路径
    if (!config_.gyro_device.empty()) {
        input_fd_ = open(config_.gyro_device.c_str(), O_RDONLY);
        if (input_fd_ >= 0) {
            device_path_ = config_.gyro_device;
            LOG_INFO("[GyroReader] 使用指定设备: %s", device_path_.c_str());
            return true;
        }
        LOG_WARN("[GyroReader] 指定设备 %s 打不开，尝试自动扫描",
                 config_.gyro_device.c_str());
    }

    // 自动扫描 /dev/input/event*
    DIR* dir = opendir("/dev/input");
    if (!dir) {
        LOG_ERROR("[GyroReader] 无法打开 /dev/input/");
        return false;
    }

    char name_buf[256];
    struct dirent* de;
    bool found = false;

    while ((de = readdir(dir)) != nullptr) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;

        int fd = openat(dirfd(dir), de->d_name, O_RDONLY);
        if (fd < 0) continue;

        memset(name_buf, 0, sizeof(name_buf));
        if (ioctl(fd, EVIOCGNAME(sizeof(name_buf) - 1), name_buf) < 1) {
            close(fd);
            continue;
        }

        if (strcmp(name_buf, "gyro") == 0) {
            input_fd_ = fd;
            device_path_ = std::string("/dev/input/") + de->d_name;
            found = true;
            break;
        }
        close(fd);
    }
    closedir(dir);

    if (!found) {
        LOG_ERROR("[GyroReader] 在 /dev/input/ 中未找到 name=\"gyro\" 的设备");
    } else {
        LOG_INFO("[GyroReader] 找到陀螺仪设备: %s", device_path_.c_str());
    }
    return found;
}

// ================================================================
// 校准
// ================================================================

bool GyroReader::calibrate() {
    int fd = open(config_.calib_sysfs.c_str(), O_RDWR);
    if (fd < 0) {
        LOG_WARN("[GyroReader] 打开校准节点 %s 失败", config_.calib_sysfs.c_str());
        return false;
    }

    // 写 "1" 触发校准 (设备必须水平静止)
    LOG_INFO("[GyroReader] 正在校准陀螺仪...");
    if (write(fd, "1", 1) != 1) {
        LOG_WARN("[GyroReader] 触发校准失败");
        close(fd);
        return false;
    }
    usleep(100 * 1000);  // 等待校准完成

    // 读取校准偏移值
    char buf[128] = {0};
    ssize_t ret = read(fd, buf, sizeof(buf) - 1);
    close(fd);

    if (ret < 18) {
        LOG_WARN("[GyroReader] 读取校准值失败 (ret=%zd)", ret);
        return false;
    }

    // 解析: 与驱动输出格式匹配
    // 格式示例: "calibration: 123, -45, 67\n" 或 "offset: [123, -45, 67]\n"
    // 尝试多种解析方式
    char* ptr = buf;

    // 跳到第一个数字
    while (*ptr && (*ptr < '0' || *ptr > '9') && *ptr != '-') ptr++;
    calib_offset_x_ = atoi(ptr);

    // 跳到第二个数字
    ptr = strchr(ptr, ',');
    if (!ptr) return false;
    ptr++;
    while (*ptr == ' ') ptr++;
    calib_offset_y_ = atoi(ptr);

    // 跳到第三个数字
    ptr = strchr(ptr, ',');
    if (!ptr) return false;
    ptr++;
    while (*ptr == ' ') ptr++;
    calib_offset_z_ = atoi(ptr);

    LOG_INFO("[GyroReader] 校准偏移: [%d, %d, %d]",
             calib_offset_x_, calib_offset_y_, calib_offset_z_);
    return true;
}

// ================================================================
// 读取循环
// ================================================================

void GyroReader::readLoop() {
    struct input_event ev;
    int gyro_raw_x = 0, gyro_raw_y = 0, gyro_raw_z = 0;

    while (!stop_flag_.load()) {
        ssize_t n = read(input_fd_, &ev, sizeof(ev));
        if (n != sizeof(ev)) {
            if (!stop_flag_.load()) {
                LOG_ERROR("[GyroReader] 读取数据失败 (n=%zd)", n);
            }
            break;
        }

        if (ev.type == EV_ABS) {
            if (ev.code == ABS_RX)       gyro_raw_x = ev.value;
            else if (ev.code == ABS_RY)  gyro_raw_y = ev.value;
            else if (ev.code == ABS_RZ)  gyro_raw_z = ev.value;
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            // 同步事件: 一帧数据完整，计算角速度
            float gx = (gyro_raw_x - calib_offset_x_) / scale_;
            float gy = (gyro_raw_y - calib_offset_y_) / scale_;
            float gz = (gyro_raw_z - calib_offset_z_) / scale_;

            // 更新角速度数据
            {
                std::lock_guard<std::mutex> lock(data_mutex_);
                gyro_x_ = gx;
                gyro_y_ = gy;
                gyro_z_ = gz;
            }

            // 计算三轴幅值 → 更新晃动状态
            float magnitude = std::sqrt(gx * gx + gy * gy + gz * gz);
            updateShakingState(magnitude);
        }
    }
}

// ================================================================
// 晃动判定 (基于幅值 + 时间窗口去抖)
// ================================================================

void GyroReader::updateShakingState(float magnitude_dps) {
    using namespace std::chrono;
    auto now_ms = duration_cast<milliseconds>(
        system_clock::now().time_since_epoch()).count();

    bool over_threshold = (magnitude_dps >= config_.shake_threshold_dps);

    if (over_threshold) {
        // 超过阈值: 记录晃动开始时间
        if (!shaking_.load(std::memory_order_relaxed)) {
            if (shake_start_time_ms_ == 0) {
                shake_start_time_ms_ = now_ms;
            } else if ((now_ms - shake_start_time_ms_) >= config_.shake_confirm_ms) {
                // 持续超过阈值达到确认时间 → 确认晃动
                shaking_.store(true, std::memory_order_release);
                LOG_INFO("[GyroReader] 检测到晃动 (mag=%.1f °/s)", magnitude_dps);
            }
        }
        shake_end_time_ms_ = 0;  // 还在晃动，重置结束计时
    } else {
        // 低于阈值
        if (shaking_.load(std::memory_order_relaxed)) {
            if (shake_end_time_ms_ == 0) {
                shake_end_time_ms_ = now_ms;
            } else if ((now_ms - shake_end_time_ms_) >= config_.shake_quiet_ms) {
                // 持续低于阈值达到静默时间 → 晃动结束
                shaking_.store(false, std::memory_order_release);
                shake_start_time_ms_ = 0;
                shake_end_time_ms_ = 0;
                LOG_INFO("[GyroReader] 晃动结束");
            }
        } else {
            shake_start_time_ms_ = 0;  // 没在晃动，重置
        }
    }
}

// ================================================================
// 查询接口
// ================================================================

void GyroReader::getAngularVelocity(float& gx, float& gy, float& gz) const {
    std::lock_guard<std::mutex> lock(data_mutex_);
    gx = gyro_x_;
    gy = gyro_y_;
    gz = gyro_z_;
}

} // namespace lpd
