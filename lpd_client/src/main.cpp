/**
 * @file main.cpp
 * @brief lpd_client 入口 — TCP 文件接收客户端
 *
 * 用法:
 *   lpd_client --host 192.168.1.100 --port 19100 --output-dir ./received
 *
 * 支持 Ctrl+C 优雅退出，打印接收统计。
 */

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>

#include "network/FileClient.h"

namespace {

std::atomic<bool> g_stop{false};

void SignalHandler(int /*sig*/) {
    g_stop.store(true);
}

void PrintUsage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "\n"
              << "LPD File Receiver — 连接到 lowpower_detection 并接收 MP4 文件\n"
              << "\n"
              << "Options:\n"
              << "  --host <ip>        服务器 IP 地址 (default: 127.0.0.1)\n"
              << "  --port <port>      服务器端口 (default: 19100)\n"
              << "  --output-dir <dir> 文件保存目录 (default: ./received)\n"
              << "  --help             显示此帮助信息\n"
              << "\n"
              << "Example:\n"
              << "  " << prog << " --host 192.168.1.100 --port 19100 --output-dir ./clips\n"
              << "\n"
              << "Signal: Ctrl+C 优雅退出并打印统计\n"
              << std::endl;
}

struct Options {
    std::string host = "127.0.0.1";
    int port = 19100;
    std::string output_dir = "./received";
};

bool ParseArgs(int argc, char** argv, Options* opts) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            PrintUsage(argv[0]);
            std::exit(0);
        } else if (arg == "--host") {
            if (++i >= argc) {
                std::cerr << "missing value for --host" << std::endl;
                return false;
            }
            opts->host = argv[i];
        } else if (arg == "--port") {
            if (++i >= argc) {
                std::cerr << "missing value for --port" << std::endl;
                return false;
            }
            opts->port = std::atoi(argv[i]);
            if (opts->port <= 0 || opts->port > 65535) {
                std::cerr << "invalid port: " << argv[i] << std::endl;
                return false;
            }
        } else if (arg == "--output-dir") {
            if (++i >= argc) {
                std::cerr << "missing value for --output-dir" << std::endl;
                return false;
            }
            opts->output_dir = argv[i];
        } else {
            std::cerr << "unknown option: " << arg << std::endl;
            PrintUsage(argv[0]);
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    Options opts;
    if (!ParseArgs(argc, argv, &opts)) return 1;

    std::cout << "lpd_client — LPD File Receiver\n"
              << "  server: " << opts.host << ":" << opts.port << "\n"
              << "  output: " << opts.output_dir << "\n"
              << std::endl;

    // 注册信号处理
    std::signal(SIGINT, SignalHandler);
    std::signal(SIGTERM, SignalHandler);

    lpd::FileClient client;
    std::string error;

    // 连接到服务器（带重试）
    constexpr int kMaxRetries = 10;
    bool connected = false;
    for (int retry = 0; retry < kMaxRetries && !g_stop.load(); ++retry) {
        if (retry > 0) {
            std::cerr << "[lpd_client] retry " << retry << "/" << kMaxRetries
                      << " in 3s..." << std::endl;
            for (int s = 0; s < 30 && !g_stop.load(); ++s) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        if (client.Connect(opts.host, opts.port, &error)) {
            connected = true;
            break;
        }
        std::cerr << "[lpd_client] connect failed: " << error << std::endl;
    }

    if (!connected) {
        std::cerr << "[lpd_client] failed to connect after " << kMaxRetries
                  << " attempts" << std::endl;
        return 1;
    }

    // 主循环：持续等待并接收文件
    while (!g_stop.load() && client.IsConnected()) {
        std::string received_path;
        if (!client.ReceiveFile(opts.output_dir, &received_path, &error)) {
            if (g_stop.load()) break;
            std::cerr << "[lpd_client] receive error: " << error << std::endl;

            // 尝试重连
            client.Close();
            for (int retry = 0; retry < kMaxRetries && !g_stop.load(); ++retry) {
                std::this_thread::sleep_for(std::chrono::seconds(3));
                if (g_stop.load()) break;
                std::cout << "[lpd_client] reconnecting (" << (retry + 1) << "/"
                          << kMaxRetries << ")..." << std::endl;
                if (client.Connect(opts.host, opts.port, &error)) {
                    std::cout << "[lpd_client] reconnected" << std::endl;
                    break;
                }
                std::cerr << "[lpd_client] reconnect failed: " << error << std::endl;
            }
        }
    }

    // 打印统计
    std::cout << "\n[lpd_client] stopping...\n"
              << "  files received: " << client.FilesReceived() << "\n"
              << "  total bytes:    " << client.TotalBytesReceived() << std::endl;

    client.Close();
    return 0;
}
