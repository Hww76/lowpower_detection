/**
 * @file file_sender.cpp
 * @brief TCP 文件发送服务器实现 — LPD 协议 + KeepAlive + 断线重连支持
 */

#include "streaming/file_sender.h"
#include "utils/logger.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>

namespace lpd {

// ================================================================
// 协议结构 (与 lpd_client Protocol.h 保持同步)
// ================================================================

namespace protocol {

static const char kMagic[4] = {'L', 'P', 'D', 'C'};

enum class MessageType : std::uint16_t {
    kKeepAlive    = 0,
    kFileTransfer = 1,
    kBye          = 2,
};

#pragma pack(push, 1)
struct MessageHeader {
    char head_id[4];
    std::uint16_t message_type;
    std::uint16_t sub_type;
    std::uint32_t payload_length;
};

struct FileMeta {
    std::uint64_t file_size;
    std::uint32_t name_len;
};
#pragma pack(pop)

}  // namespace protocol

// ================================================================
// FileSender 实现
// ================================================================

FileSender::FileSender() = default;

FileSender::~FileSender() {
    stop();
}

bool FileSender::initialize(const AppConfig& config) {
    config_ = config;
    port_ = config_.file_sender_port;
    LOG_INFO("[FileSender] 初始化完成, 端口: %d", port_);
    return true;
}

void FileSender::start() {
    if (port_ <= 0) {
        LOG_WARN("[FileSender] 端口无效 (%d), 跳过启动", port_);
        return;
    }

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        LOG_ERROR("[FileSender] socket() 失败: %s", std::strerror(errno));
        return;
    }

    int reuse = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    int flags = ::fcntl(listen_fd_, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(listen_fd_, F_SETFL, flags | O_NONBLOCK);
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = ::htons(static_cast<std::uint16_t>(port_));
    addr.sin_addr.s_addr = INADDR_ANY;

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOG_ERROR("[FileSender] bind() 失败: %s", std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return;
    }

    if (::listen(listen_fd_, 8) < 0) {
        LOG_ERROR("[FileSender] listen() 失败: %s", std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return;
    }

    running_ = true;
    accept_thread_ = std::thread(&FileSender::acceptLoop, this);
    LOG_INFO("[FileSender] TCP 服务已启动, 监听 0.0.0.0:%d", port_);
}

void FileSender::stop() {
    running_ = false;

    closeListenSocket();

    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }

    // 断开所有客户端: shutdown 先唤醒阻塞的 send/recv, 再 join
    std::vector<std::shared_ptr<Client>> clients_copy;
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        clients_copy.swap(clients_);
    }

    for (auto& client : clients_copy) {
        if (client) {
            client->alive = false;
            if (client->fd >= 0) {
                ::shutdown(client->fd, SHUT_RDWR);  // 唤醒阻塞的 send/recv
            }
            if (client->reader_thread.joinable()) {
                client->reader_thread.join();
            }
            if (client->send_thread.joinable()) {
                client->send_thread.join();
            }
            if (client->fd >= 0) {
                ::close(client->fd);
                client->fd = -1;
            }
        }
    }

    LOG_INFO("[FileSender] 已停止");
}

void FileSender::sendFile(const std::string& file_path) {
    if (!running_.load()) return;

    struct stat st;
    if (::stat(file_path.c_str(), &st) != 0) {
        LOG_ERROR("[FileSender] 文件不存在: %s", file_path.c_str());
        return;
    }

    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        pending_files_.push_back(file_path);
    }

    LOG_INFO("[FileSender] 文件已加入发送队列: %s (%ld bytes)",
             file_path.c_str(), static_cast<long>(st.st_size));
}

int FileSender::clientCount() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(clients_mutex_));
    return static_cast<int>(clients_.size());
}

// ================================================================
// Accept 线程
// ================================================================

void FileSender::acceptLoop() {
    while (running_.load()) {
        sockaddr_in client_addr{};
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = ::accept(listen_fd_,
                                 reinterpret_cast<sockaddr*>(&client_addr),
                                 &addr_len);
        if (client_fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                continue;
            }
            LOG_WARN("[FileSender] accept() 失败: %s", std::strerror(errno));
            break;
        }

        int flag = 1;
        ::setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));

        char ip_str[INET_ADDRSTRLEN];
        ::inet_ntop(AF_INET, &client_addr.sin_addr, ip_str, sizeof(ip_str));
        int client_port = ::ntohs(client_addr.sin_port);

        auto client = std::make_shared<Client>();
        client->fd = client_fd;
        client->address = std::string(ip_str) + ":" + std::to_string(client_port);

        // 启动读取线程 + 发送线程
        client->reader_thread = std::thread(&FileSender::clientReaderLoop, this, client);
        client->send_thread = std::thread(&FileSender::clientSendLoop, this, client);

        {
            std::lock_guard<std::mutex> lock(clients_mutex_);
            clients_.push_back(client);
        }

        LOG_INFO("[FileSender] 客户端已连接: %s (当前 %zu 个)",
                 client->address.c_str(), clients_.size());
    }
}

// ================================================================
// 客户端发送 + KeepAlive 线程
// ================================================================

void FileSender::clientSendLoop(std::shared_ptr<Client> client) {
    LOG_INFO("[FileSender] 发送线程启动: %s", client->address.c_str());

    auto last_keepalive = std::chrono::steady_clock::now();
    constexpr auto kKeepAliveInterval = std::chrono::seconds(2);

    while (client->alive.load() && running_.load()) {
        auto now = std::chrono::steady_clock::now();

        // ---- 定期 KeepAlive (客户端 5s 超时, 每 2s 发一次) ----
        if (now - last_keepalive >= kKeepAliveInterval) {
            if (!sendKeepAlive(client->fd)) {
                LOG_WARN("[FileSender] KeepAlive 失败: %s", client->address.c_str());
                break;
            }
            last_keepalive = now;
        }

        // ---- 检查新文件 ----
        std::string file_path;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            for (const auto& path : pending_files_) {
                // 提取 basename 去重
                std::string bn = path;
                auto pos = bn.find_last_of("/\\");
                if (pos != std::string::npos) bn = bn.substr(pos + 1);

                if (client->sent_files.count(bn) == 0) {
                    file_path = path;
                    client->sent_files.insert(bn);
                    break;
                }
            }
        }

        if (!file_path.empty()) {
            LOG_INFO("[FileSender] 发送文件给 %s: %s",
                     client->address.c_str(), file_path.c_str());

            if (!sendFileTo(client->fd, file_path)) {
                LOG_WARN("[FileSender] 发送失败: %s → %s",
                         file_path.c_str(), client->address.c_str());
                break;
            }

            LOG_INFO("[FileSender] 发送完成: %s → %s",
                     file_path.c_str(), client->address.c_str());

            // 发送后立即刷新 KeepAlive 时间戳
            last_keepalive = std::chrono::steady_clock::now();
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    // 服务器退出时发送 Bye
    if (!running_.load() && client->fd >= 0) {
        sendBye(client->fd);
    }

    // 清理
    if (client->fd >= 0) {
        ::shutdown(client->fd, SHUT_RDWR);
        ::close(client->fd);
        client->fd = -1;
    }
    client->alive = false;

    // 从客户端列表移除
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        clients_.erase(
            std::remove_if(clients_.begin(), clients_.end(),
                           [](const std::shared_ptr<Client>& c) {
                               return c == nullptr || !c->alive.load();
                           }),
            clients_.end());
    }

    LOG_INFO("[FileSender] 客户端已断开: %s", client->address.c_str());
}

// ================================================================
// 客户端 KeepAlive 读取线程
// ================================================================

void FileSender::clientReaderLoop(std::shared_ptr<Client> client) {
    char discard[256];
    while (client->alive.load() && running_.load()) {
        ssize_t n = ::recv(client->fd, discard, sizeof(discard), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
            break;  // 连接出错
        }
        if (n == 0) {
            // 客户端正常关闭
            client->alive = false;
            break;
        }
        // n > 0: 丢弃客户端发来的 KeepAlive
    }
}

// ================================================================
// 发送单个文件 (LPD 协议)
// ================================================================

static bool sendAll(int fd, const void* data, std::size_t len) {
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

bool FileSender::sendFileTo(int fd, const std::string& file_path) {
    struct stat st;
    if (::stat(file_path.c_str(), &st) != 0) {
        LOG_ERROR("[FileSender] stat() 失败: %s", file_path.c_str());
        return false;
    }

    std::string base_name = file_path;
    {
        std::size_t pos = base_name.find_last_of("/\\");
        if (pos != std::string::npos) {
            base_name = base_name.substr(pos + 1);
        }
    }

    // 构建 LPD 头部 (一次 sendmsg 发送 header + meta + filename)
    protocol::MessageHeader header{};
    std::memcpy(header.head_id, protocol::kMagic, 4);
    header.message_type = static_cast<std::uint16_t>(protocol::MessageType::kFileTransfer);
    header.sub_type = 0;
    header.payload_length = static_cast<std::uint32_t>(
        sizeof(protocol::FileMeta) + base_name.size() + st.st_size);

    protocol::FileMeta meta{};
    meta.file_size = static_cast<std::uint64_t>(st.st_size);
    meta.name_len  = static_cast<std::uint32_t>(base_name.size());

    iovec iov[3];
    iov[0].iov_base = &header;
    iov[0].iov_len  = sizeof(header);
    iov[1].iov_base = &meta;
    iov[1].iov_len  = sizeof(meta);
    iov[2].iov_base = const_cast<char*>(base_name.c_str());
    iov[2].iov_len  = base_name.size();

    msghdr msg{};
    msg.msg_iov = iov;
    msg.msg_iovlen = 3;

    ssize_t sent = ::sendmsg(fd, &msg, MSG_NOSIGNAL);
    if (sent != static_cast<ssize_t>(sizeof(header) + sizeof(meta) + base_name.size())) {
        LOG_ERROR("[FileSender] sendmsg() 头部失败: %s", std::strerror(errno));
        return false;
    }

    // 发送文件内容
    std::ifstream file(file_path, std::ios::binary);
    if (!file.is_open()) {
        LOG_ERROR("[FileSender] 无法打开文件: %s", file_path.c_str());
        return false;
    }

    constexpr std::size_t kChunkSize = 256 * 1024;
    std::vector<char> buffer(kChunkSize);
    std::uint64_t remaining = meta.file_size;

    while (remaining > 0) {
        std::size_t to_read = (remaining < kChunkSize) ?
                              static_cast<std::size_t>(remaining) : kChunkSize;
        file.read(buffer.data(), static_cast<std::streamsize>(to_read));
        std::streamsize read_bytes = file.gcount();
        if (read_bytes <= 0) break;

        if (!sendAll(fd, buffer.data(), static_cast<std::size_t>(read_bytes))) {
            LOG_ERROR("[FileSender] send() 数据失败: %s", std::strerror(errno));
            return false;
        }
        remaining -= static_cast<std::size_t>(read_bytes);
    }

    return remaining == 0;
}

// ================================================================
// KeepAlive / Bye
// ================================================================

bool FileSender::sendKeepAlive(int fd) {
    protocol::MessageHeader header{};
    std::memcpy(header.head_id, protocol::kMagic, 4);
    header.message_type = static_cast<std::uint16_t>(protocol::MessageType::kKeepAlive);
    header.sub_type = 0;
    header.payload_length = 0;
    return sendAll(fd, &header, sizeof(header));
}

bool FileSender::sendBye(int fd) {
    protocol::MessageHeader header{};
    std::memcpy(header.head_id, protocol::kMagic, 4);
    header.message_type = static_cast<std::uint16_t>(protocol::MessageType::kBye);
    header.sub_type = 0;
    header.payload_length = 0;
    LOG_INFO("[FileSender] 发送 Bye (fd=%d)", fd);
    return sendAll(fd, &header, sizeof(header));
}

void FileSender::closeListenSocket() {
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
}

}  // namespace lpd
