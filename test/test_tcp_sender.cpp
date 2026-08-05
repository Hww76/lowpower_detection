/**
 * @file test_tcp_sender.cpp
 * @brief TCP 连接性测试 — 使用 LPD 协议向 lpd_client 发送 clips/ 下所有 MP4 文件
 *
 * 协议: LPD 二进制协议 (与 file_sender.cpp / lpd_client 一致)
 *   魔数 "LPDC" + MessageHeader(12B) + FileMeta(12B) + filename + file_data
 *
 * 功能:
 *   1. 在指定端口持续监听 TCP 连接
 *   2. 客户端连接后扫描 clips/ 目录，逐个发送所有 .mp4 文件
 *   3. 全发完后发送 Bye 消息，等待下一个客户端连接
 *   4. 空闲/传输间隙发送 KeepAlive，读取并丢弃客户端的 KeepAlive
 *   5. Ctrl+C 退出时显示发送成功的文件总量
 *
 * 用法:
 *   ./test_tcp_sender [port] [clips_dir]
 *
 * 默认 port=19100, clips_dir=./clips
 */

#include "utils/logger.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

// ================================================================
// LPD 协议结构 (与 lpd_client Protocol.h 保持一致)
// ================================================================

#pragma pack(push, 1)

static const char kMagic[4] = {'L', 'P', 'D', 'C'};

enum class LpdMsgType : std::uint16_t {
    kKeepAlive    = 0,
    kFileTransfer = 1,
    kBye          = 2,
};

struct LpdHeader {
    char head_id[4];
    std::uint16_t message_type;
    std::uint16_t sub_type;
    std::uint32_t payload_length;
};

struct LpdFileMeta {
    std::uint64_t file_size;
    std::uint32_t name_len;
};

#pragma pack(pop)

namespace {

std::atomic<bool> g_quit{false};
std::atomic<int64_t> g_total_sent{0};

void signalHandler(int sig) {
    if (sig == SIGINT || sig == SIGTERM) {
        LOG_INFO("收到退出信号 (signal=%d), 准备停止...", sig);
        g_quit.store(true);
    }
}

/// 完整发送 len 字节
bool sendAll(int fd, const void* data, std::size_t len) {
    const char* p = static_cast<const char*>(data);
    std::size_t remaining = len;
    while (remaining > 0) {
        ssize_t n = ::send(fd, p, remaining, MSG_NOSIGNAL);
        if (n <= 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += n;
        remaining -= static_cast<std::size_t>(n);
    }
    return true;
}

/// 发送单个文件 (LPD 协议)
bool sendFile(int fd, const std::string& file_path) {
    struct stat st;
    if (::stat(file_path.c_str(), &st) != 0) {
        LOG_ERROR("[TCP-Sender] stat() 失败: %s (%s)", file_path.c_str(), std::strerror(errno));
        return false;
    }

    std::string base_name = file_path;
    {
        std::size_t pos = base_name.find_last_of("/\\");
        if (pos != std::string::npos) {
            base_name = base_name.substr(pos + 1);
        }
    }

    LOG_INFO("[TCP-Sender] 开始发送: %s (%ld bytes)", base_name.c_str(), (long)st.st_size);

    // 构建 LPD 头部
    LpdHeader header{};
    std::memcpy(header.head_id, kMagic, 4);
    header.message_type = static_cast<std::uint16_t>(LpdMsgType::kFileTransfer);
    header.sub_type = 0;
    header.payload_length = static_cast<std::uint32_t>(
        sizeof(LpdFileMeta) + base_name.size() + st.st_size);

    LpdFileMeta meta{};
    meta.file_size = static_cast<std::uint64_t>(st.st_size);
    meta.name_len  = static_cast<std::uint32_t>(base_name.size());

    // 一次 writev 发送 header + meta + filename (原子发送)
    iovec iov[3];
    iov[0].iov_base = &header;
    iov[0].iov_len  = sizeof(header);
    iov[1].iov_base = &meta;
    iov[1].iov_len  = sizeof(meta);
    iov[2].iov_base = const_cast<char*>(base_name.data());
    iov[2].iov_len  = base_name.size();

    msghdr msg{};
    msg.msg_iov = iov;
    msg.msg_iovlen = 3;

    ssize_t sent = ::sendmsg(fd, &msg, MSG_NOSIGNAL);
    if (sent != static_cast<ssize_t>(sizeof(header) + sizeof(meta) + base_name.size())) {
        LOG_ERROR("[TCP-Sender] 发送协议头失败: %s", std::strerror(errno));
        return false;
    }

    // 发送文件内容 (分块)
    std::ifstream file(file_path, std::ios::binary);
    if (!file.is_open()) {
        LOG_ERROR("[TCP-Sender] 无法打开文件: %s", file_path.c_str());
        return false;
    }

    constexpr std::size_t kChunk = 256 * 1024;
    std::vector<char> buffer(kChunk);
    std::uint64_t remaining = static_cast<std::uint64_t>(st.st_size);

    while (remaining > 0) {
        std::size_t to_read = (remaining < kChunk) ? static_cast<std::size_t>(remaining) : kChunk;
        file.read(buffer.data(), static_cast<std::streamsize>(to_read));
        std::streamsize bytes_read = file.gcount();
        if (bytes_read <= 0) break;

        if (!sendAll(fd, buffer.data(), static_cast<std::size_t>(bytes_read))) {
            LOG_ERROR("[TCP-Sender] 发送数据失败: %s (%s)", base_name.c_str(), std::strerror(errno));
            return false;
        }
        remaining -= static_cast<std::size_t>(bytes_read);
    }

    if (remaining != 0) {
        LOG_ERROR("[TCP-Sender] 文件发送不完整: %s (剩余 %lu bytes)", base_name.c_str(), (unsigned long)remaining);
        return false;
    }

    LOG_INFO("[TCP-Sender] ✓ 发送完成: %s (%ld bytes)", base_name.c_str(), (long)st.st_size);
    return true;
}

/// 发送 KeepAlive 消息
bool sendKeepAlive(int fd) {
    LpdHeader header{};
    std::memcpy(header.head_id, kMagic, 4);
    header.message_type = static_cast<std::uint16_t>(LpdMsgType::kKeepAlive);
    header.sub_type = 0;
    header.payload_length = 0;
    return sendAll(fd, &header, sizeof(header));
}

/// 发送 Bye 消息
bool sendBye(int fd) {
    LpdHeader header{};
    std::memcpy(header.head_id, kMagic, 4);
    header.message_type = static_cast<std::uint16_t>(LpdMsgType::kBye);
    header.sub_type = 0;
    header.payload_length = 0;
    return sendAll(fd, &header, sizeof(header));
}

/// 扫描目录，返回所有 .mp4 文件的完整路径 (按名称排序)
std::vector<std::string> scanMp4Files(const std::string& dir_path) {
    std::vector<std::string> files;
    DIR* dir = ::opendir(dir_path.c_str());
    if (!dir) {
        LOG_ERROR("[TCP-Sender] 无法打开目录: %s (%s)", dir_path.c_str(), std::strerror(errno));
        return files;
    }

    struct dirent* entry;
    while ((entry = ::readdir(dir)) != nullptr) {
        std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        if (name.size() < 5) continue;

        std::string ext = name.substr(name.size() - 4);
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        if (ext != ".mp4") continue;

        files.push_back(dir_path + "/" + name);
    }
    ::closedir(dir);

    std::sort(files.begin(), files.end());
    return files;
}

/// 处理单个客户端连接
/// 先发完所有已有文件，之后保持连接：定期扫描新文件并发送，定期 KeepAlive
void handleClient(int client_fd, const std::string& clips_dir) {
    LOG_INFO("[TCP-Sender] 客户端已连接 (fd=%d)", client_fd);

    int flag = 1;
    ::setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));

    // ---- 后台线程：读取并丢弃客户端的 KeepAlive 消息 ----
    std::atomic<bool> client_alive{true};
    std::thread reader([&]() {
        char discard[256];
        while (client_alive.load() && !g_quit.load()) {
            ssize_t n = ::recv(client_fd, discard, sizeof(discard), MSG_DONTWAIT);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    continue;
                }
                break;
            }
            if (n == 0) {
                LOG_INFO("[TCP-Sender] 客户端关闭了连接 (fd=%d)", client_fd);
                client_alive.store(false);
                break;
            }
        }
    });

    // ---- 阶段1: 发送所有已有文件 ----
    auto files = scanMp4Files(clips_dir);
    LOG_INFO("[TCP-Sender] clips/ 目录找到 %zu 个 MP4 文件", files.size());

    int sent_count = 0;
    // 记录已发送的文件名，避免后续重复发送
    std::set<std::string> sent_names;

    for (const auto& path : files) {
        if (g_quit.load() || !client_alive.load()) break;

        if (sendFile(client_fd, path)) {
            sent_count++;
            g_total_sent.fetch_add(1);
            // 记录已发送的 basename
            std::string bn = path;
            auto pos = bn.find_last_of("/\\");
            if (pos != std::string::npos) bn = bn.substr(pos + 1);
            sent_names.insert(bn);
        } else {
            LOG_WARN("[TCP-Sender] 发送失败，连接已断开: %s", path.c_str());
            client_alive.store(false);
            break;
        }
    }

    LOG_INFO("[TCP-Sender] 初始化发送完成: %d 个文件，保持连接等待新文件...", sent_count);

    // ---- 阶段2: 保持连接，定期扫描新文件 ----
    auto last_keepalive = std::chrono::steady_clock::now();
    constexpr auto kKeepAliveInterval = std::chrono::seconds(2);
    constexpr auto kRescanInterval = std::chrono::seconds(3);
    auto last_rescan = std::chrono::steady_clock::now();

    while (client_alive.load() && !g_quit.load()) {
        auto now = std::chrono::steady_clock::now();

        // 定期发送 KeepAlive (客户端 30s 超时，每 2s 发一次)
        if (now - last_keepalive >= kKeepAliveInterval) {
            if (!sendKeepAlive(client_fd)) {
                LOG_WARN("[TCP-Sender] KeepAlive 失败，连接已断开");
                client_alive.store(false);
                break;
            }
            last_keepalive = now;
        }

        // 定期重新扫描目录，发送新文件
        if (now - last_rescan >= kRescanInterval) {
            auto current_files = scanMp4Files(clips_dir);
            for (const auto& path : current_files) {
                if (g_quit.load() || !client_alive.load()) break;

                std::string bn = path;
                auto pos = bn.find_last_of("/\\");
                if (pos != std::string::npos) bn = bn.substr(pos + 1);

                // 跳过已发送的文件
                if (sent_names.count(bn)) continue;

                LOG_INFO("[TCP-Sender] 发现新文件: %s", bn.c_str());
                if (sendFile(client_fd, path)) {
                    sent_count++;
                    g_total_sent.fetch_add(1);
                    sent_names.insert(bn);
                } else {
                    LOG_WARN("[TCP-Sender] 发送新文件失败，连接已断开");
                    client_alive.store(false);
                    break;
                }
            }
            last_rescan = now;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    // 仅在服务器主动退出时发 Bye
    if (g_quit.load() && client_alive.load()) {
        sendBye(client_fd);
        LOG_INFO("[TCP-Sender] 服务器退出，已发送 Bye");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }

    // 清理
    client_alive.store(false);
    if (reader.joinable()) reader.join();

    ::shutdown(client_fd, SHUT_RDWR);
    ::close(client_fd);

    LOG_INFO("[TCP-Sender] 客户端断开 (fd=%d), 本连接共发送 %d 个文件",
             client_fd, sent_count);
}

/// 创建监听 socket
int createListenSocket(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        LOG_ERROR("[TCP-Sender] socket() 失败: %s", std::strerror(errno));
        return -1;
    }

    int reuse = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = ::htons(static_cast<std::uint16_t>(port));
    addr.sin_addr.s_addr = INADDR_ANY;

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOG_ERROR("[TCP-Sender] bind() 失败: %s", std::strerror(errno));
        ::close(fd);
        return -1;
    }

    if (::listen(fd, 8) < 0) {
        LOG_ERROR("[TCP-Sender] listen() 失败: %s", std::strerror(errno));
        ::close(fd);
        return -1;
    }

    return fd;
}

}  // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);

    int port = 19100;
    std::string clips_dir = "./clips";
    if (argc >= 2) port = std::atoi(argv[1]);
    if (argc >= 3) clips_dir = argv[2];

    printf("\n");
    printf("╔══════════════════════════════════════════╗\n");
    printf("║   TCP Sender Test — LPD 协议批量传输     ║\n");
    printf("╠══════════════════════════════════════════╣\n");
    printf("║  端口: %-5d                             ║\n", port);
    printf("║  目录: %-32s ║\n", clips_dir.c_str());
    printf("║  协议: LPD (magic LPDC)                 ║\n");
    printf("║  按 Ctrl+C 退出                          ║\n");
    printf("╚══════════════════════════════════════════╝\n\n");

    int listen_fd = createListenSocket(port);
    if (listen_fd < 0) {
        LOG_ERROR("[TCP-Sender] 监听启动失败，退出");
        return 1;
    }

    LOG_INFO("[TCP-Sender] TCP 服务已启动，监听 0.0.0.0:%d", port);
    LOG_INFO("[TCP-Sender] 等待客户端连接...");

    while (!g_quit.load()) {
        sockaddr_in client_addr{};
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = ::accept(listen_fd,
                                 reinterpret_cast<sockaddr*>(&client_addr),
                                 &addr_len);

        if (client_fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                continue;
            }
            LOG_ERROR("[TCP-Sender] accept() 失败: %s", std::strerror(errno));
            break;
        }

        char ip_str[INET_ADDRSTRLEN];
        ::inet_ntop(AF_INET, &client_addr.sin_addr, ip_str, sizeof(ip_str));
        LOG_INFO("[TCP-Sender] 新连接: %s:%d", ip_str, ::ntohs(client_addr.sin_port));

        handleClient(client_fd, clips_dir);

        if (g_quit.load()) break;
    }

    ::shutdown(listen_fd, SHUT_RDWR);
    ::close(listen_fd);

    printf("\n");
    printf("╔══════════════════════════════════════════╗\n");
    printf("║           传输统计                        ║\n");
    printf("╠══════════════════════════════════════════╣\n");
    printf("║  累计成功发送: %-5lld 个文件              ║\n", (long long)g_total_sent.load());
    printf("╚══════════════════════════════════════════╝\n");

    LOG_INFO("[TCP-Sender] 已停止，共发送 %lld 个文件", (long long)g_total_sent.load());
    return 0;
}
