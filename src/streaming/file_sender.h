/**
 * @file file_sender.h
 * @brief TCP 文件发送服务器
 *
 * 在 ALERT 结束后将录制的 MP4 文件发送给所有连接的 lpd_client。
 * 连接保持不断开：KeepAlive 心跳 + 新文件即时发送 + Bye 优雅退出。
 *
 * 协议: LPD 二进制协议 (magic "LPDC")
 */

#ifndef LOW_POWER_FILE_SENDER_H
#define LOW_POWER_FILE_SENDER_H

#include "config/app_config.h"

#include <memory>
#include <thread>
#include <atomic>
#include <string>
#include <vector>
#include <set>
#include <mutex>

namespace lpd {

class FileSender {
public:
    FileSender();
    ~FileSender();

    FileSender(const FileSender&) = delete;
    FileSender& operator=(const FileSender&) = delete;

    /// 初始化 (读取配置中的端口)
    bool initialize(const AppConfig& config);

    /// 启动监听线程
    void start();

    /// 停止监听，发送 Bye 后断开所有客户端
    void stop();

    /// 发送文件给所有已连接的客户端 (非阻塞，加入队列)
    void sendFile(const std::string& file_path);

    /// 是否正在运行
    bool isRunning() const { return running_.load(); }

    /// 当前连接的客户端数
    int clientCount() const;

private:
    /// 表示一个已连接的客户端
    struct Client {
        int fd = -1;
        std::string address;
        std::thread send_thread;      // 发送 + KeepAlive 线程
        std::thread reader_thread;    // 读取客户端 KeepAlive 线程
        std::atomic<bool> alive{true};
        std::set<std::string> sent_files;  // 已发送的文件名 (basename)，防重复
    };

    /// Accept 线程循环
    void acceptLoop();

    /// 单个客户端发送 + KeepAlive 循环
    void clientSendLoop(std::shared_ptr<Client> client);

    /// 读取并丢弃客户端发来的 KeepAlive
    void clientReaderLoop(std::shared_ptr<Client> client);

    /// 向单个客户端发送一个文件 (LPD 协议)
    bool sendFileTo(int fd, const std::string& file_path);

    /// 发送 KeepAlive 消息
    bool sendKeepAlive(int fd);

    /// 发送 Bye 消息
    bool sendBye(int fd);

    /// 关闭监听 socket
    void closeListenSocket();

    AppConfig config_;
    int listen_fd_ = -1;
    int port_ = 0;

    std::atomic<bool> running_{false};
    std::thread accept_thread_;

    std::mutex clients_mutex_;
    std::vector<std::shared_ptr<Client>> clients_;

    /// 待发送文件路径队列 (所有客户端共享)
    std::mutex queue_mutex_;
    std::vector<std::string> pending_files_;
};

} // namespace lpd

#endif // LOW_POWER_FILE_SENDER_H
