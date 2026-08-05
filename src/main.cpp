/**
 * @file main.cpp
 * @brief 低功耗检测系统 — 主入口 (RK3588)
 *
 * 启动流程:
 *   1. 解析命令行参数 (--config)
 *   2. 加载 .config 配置文件 (支持 camera + file 两种采集模式)
 *   3. 创建 Pipeline (内部组装 Capture/Inference/Record/Stream)
 *   4. 启动管道
 *   5. 等待退出信号 (Ctrl+C)
 *   6. 打印统计信息
 *
 * 用法:
 *   ./low_power_detection                              # 使用 default.config
 *   ./low_power_detection --config my_config.config     # 指定配置文件
 *   ./low_power_detection -c my_config.config           # 简写
 */

#include "config/app_config.h"
#include "pipeline/pipeline.h"
#include "utils/logger.h"
#include "utils/performance.h"

#include <iostream>
#include <string>
#include <cstring>
#include <csignal>
#include <atomic>
#include <chrono>
#include <thread>
#include <ctime>

namespace {

std::atomic<bool> g_quit_flag{false};

void signalHandler(int sig) {
    if (sig == SIGINT || sig == SIGTERM) {
        LOG_INFO("收到退出信号 (signal=%d), 准备停止...", sig);
        g_quit_flag.store(true);
    }
}

void printBanner() {
    std::cout << R"(
╔══════════════════════════════════════════════════════════╗
║        Low Power Detection System - RK3588               ║
║        低功耗智能检测系统v1.0                             ║
║        Version 1.0.0 | C++17 | RKNN NPU                  ║
║        Capture: Camera (RTSP/V4L2) + File (MP4)          ║
╚══════════════════════════════════════════════════════════╝
)" << std::endl;
}

void printUsage(const char* prog) {
    std::cout << "用法: " << prog << " [选项]\n\n"
              << "选项:\n"
              << "  -c, --config <path>   指定配置文件路径 (默认: default.config)\n"
              << "  -h, --help            显示此帮助信息\n"
              << "  -v, --version         显示版本信息\n"
              << "\n"
              << "采集模式 (在配置文件中设置 camera{N}_mode):\n"
              << "  camera  - RTSP/RTMP/V4L2 实时摄像头采集\n"
              << "  file    - 本地 MP4 视频文件读取 (支持 4 路独立文件)\n"
              << "\n"
              << "环境变量:\n"
              << "  LPD_CONFIG            配置文件路径 (命令行优先)\n"
              << "  LPD_LOG_LEVEL         日志级别: 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR\n"
              << std::endl;
}

} // anonymous namespace

int main(int argc, char* argv[]) {
    printBanner();

    // ---- 注册信号处理 ----
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);

    // ---- 命令行解析 ----
    std::string config_path;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0) {
            printUsage(argv[0]);
            return 0;
        }
        if (std::strcmp(argv[i], "-v") == 0 || std::strcmp(argv[i], "--version") == 0) {
            std::cout << "Low Power Detection v1.0.0" << std::endl;
            return 0;
        }
        if ((std::strcmp(argv[i], "-c") == 0 || std::strcmp(argv[i], "--config") == 0)
            && i + 1 < argc) {
            config_path = argv[++i];
        }
    }

    // ---- 设置日志级别 ----
    const char* log_env = std::getenv("LPD_LOG_LEVEL");
    if (log_env) {
        int lv = std::atoi(log_env);
        if (lv >= 0 && lv <= 3) {
            lpd::g_log_level = static_cast<lpd::LogLevel>(lv);
        }
    }

    // ---- 加载配置 ----
    auto& config = lpd::AppConfig::getInstance();
    if (!config.load(config_path)) {
        LOG_ERROR("配置加载失败, 退出");
        return 1;
    }
    config.print();

    // ---- 创建管道 ----
    lpd::Pipeline pipeline;
    if (!pipeline.initialize(config)) {
        LOG_ERROR("管道初始化失败, 退出");
        return 1;
    }

    // ---- 启动管道 ----
    pipeline.start();
    LOG_INFO("管道已启动 (共 %d 路), 按 Ctrl+C 停止", config.cameraCount());

    // ---- 等待退出信号 ----
    while (!g_quit_flag.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    // ---- 停止管道 ----
    LOG_INFO("正在停止管道...");
    pipeline.stop();
    pipeline.printStats();

    // ---- 保存性能统计到 log/YYYY-MM-DD.log ----
    {
        auto now = std::chrono::system_clock::now();
        std::time_t t = std::chrono::system_clock::to_time_t(now);
        std::tm tm_buf;
        localtime_r(&t, &tm_buf);
        char log_file[128];
        snprintf(log_file, sizeof(log_file), "log/%04d-%02d-%02d.log",
                 tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday);
        lpd::StatsCollector::instance().printStats();
        lpd::StatsCollector::instance().saveToFile(log_file);
    }

    LOG_INFO("系统已正常退出");
    return 0;
}
