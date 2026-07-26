/**
 * @file logger.h
 * @brief 简易日志工具
 *
 * 带时间戳、日志级别、线程 ID、文件名/行号的 printf 风格日志。
 * 使用宏实现，方便输出调用位置。
 *
 * 用法:
 *   LOG_INFO("摄像头 %d 已连接", cam_id);
 *   LOG_WARN("帧率低于预期: %.1f", fps);
 *   LOG_ERROR("解码失败: %s", err_msg);
 */

#ifndef LOW_POWER_LOGGER_H
#define LOW_POWER_LOGGER_H

#include <cstdio>
#include <cstdarg>
#include <ctime>
#include <chrono>
#include <thread>
#include <string>
#include <sstream>

namespace lpd {

enum class LogLevel {
    DEBUG = 0,
    INFO  = 1,
    WARN  = 2,
    ERROR = 3
};

/// 全局日志级别（可在运行时通过环境变量 LPD_LOG_LEVEL 覆盖）
inline LogLevel g_log_level = LogLevel::INFO;

inline const char* levelStr(LogLevel lv) {
    switch (lv) {
        case LogLevel::DEBUG: return "DEBUG";
        case LogLevel::INFO:  return "INFO ";
        case LogLevel::WARN:  return "WARN ";
        case LogLevel::ERROR: return "ERROR";
    }
    return "????";
}

/// 内部实现：格式化输出一条日志
inline void logPrint(LogLevel lv, const char* file, int line,
                     const char* fmt, ...) {
    if (lv < g_log_level) return;

    // 时间戳
    auto now = std::chrono::system_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  now.time_since_epoch()) % 1000;
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    char time_buf[32];
    std::strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S",
                  std::localtime(&t));

    // 线程 ID
    std::ostringstream tid_ss;
    tid_ss << std::this_thread::get_id();
    std::string tid = tid_ss.str();
    // 截取线程 ID 末尾几位
    if (tid.length() > 6) tid = tid.substr(tid.length() - 6);

    // 缩短文件名（只取最后两个路径段）
    std::string fname(file);
    auto pos = fname.find_last_of("/\\");
    if (pos != std::string::npos) {
        auto pos2 = fname.find_last_of("/\\", pos - 1);
        if (pos2 != std::string::npos) fname = fname.substr(pos2 + 1);
        else fname = fname.substr(pos + 1);
    }

    // 日志级别颜色 (ANSI)
    const char* color = "\033[0m";
    if (lv == LogLevel::ERROR) color = "\033[31m";    // 红
    else if (lv == LogLevel::WARN)  color = "\033[33m"; // 黄
    else if (lv == LogLevel::INFO)  color = "\033[32m"; // 绿

    fprintf(stderr, "%s[%s.%03lld][%s][T:%s][%s:%d]\033[0m ",
            color, time_buf, (long long)ms.count(),
            levelStr(lv), tid.c_str(), fname.c_str(), line);

    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fprintf(stderr, "\n");
    fflush(stderr);
}

} // namespace lpd

// ---- 用户宏 ----
#define LOG_DEBUG(fmt, ...) lpd::logPrint(lpd::LogLevel::DEBUG, __FILE__, __LINE__, fmt, ##__VA_ARGS__)
#define LOG_INFO(fmt, ...)  lpd::logPrint(lpd::LogLevel::INFO,  __FILE__, __LINE__, fmt, ##__VA_ARGS__)
#define LOG_WARN(fmt, ...)  lpd::logPrint(lpd::LogLevel::WARN,  __FILE__, __LINE__, fmt, ##__VA_ARGS__)
#define LOG_ERROR(fmt, ...) lpd::logPrint(lpd::LogLevel::ERROR, __FILE__, __LINE__, fmt, ##__VA_ARGS__)

#endif // LOW_POWER_LOGGER_H
