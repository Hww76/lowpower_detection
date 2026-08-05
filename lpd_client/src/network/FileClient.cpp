/**
 * @file FileClient.cpp
 * @brief LPD TCP 文件接收客户端实现
 *
 * 参考 Audio_Video/sclient StreamClient 的 TCP 接收模式。
 */

#include "network/FileClient.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

#include "protocol/Protocol.h"

namespace lpd {

// ================================================================
// 工具函数
// ================================================================

namespace {

/** 获取当前时间字符串 (YYYYMMDD_HHMMSS) */
std::string TimestampStr() {
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    auto tm = *std::localtime(&t);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

/** 构建 socket 错误信息 */
std::string SocketError(const char* context) {
    return std::string(context) + ": " + std::strerror(errno);
}

/** 递归创建目录 */
bool MkdirRecursive(const std::string& path) {
    if (path.empty()) return true;
    struct stat st;
    if (stat(path.c_str(), &st) == 0) {
        return S_ISDIR(st.st_mode);
    }
    // 递归创建父目录
    std::size_t pos = path.find_last_of('/');
    if (pos != std::string::npos && pos > 0) {
        if (!MkdirRecursive(path.substr(0, pos))) return false;
    }
    return ::mkdir(path.c_str(), 0755) == 0 || errno == EEXIST;
}

/** 格式化文件大小 (human-readable) */
std::string FormatSize(std::uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB"};
    int unit = 0;
    double size = static_cast<double>(bytes);
    while (size >= 1024.0 && unit < 3) {
        size /= 1024.0;
        ++unit;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f %s", size, units[unit]);
    return buf;
}

}  // namespace

// ================================================================
// FileClient 实现
// ================================================================

FileClient::FileClient() = default;

FileClient::~FileClient() {
    Close();
}

bool FileClient::Connect(const std::string& host, int port, std::string* error_message) {
    Close();

    socket_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd_ < 0) {
        if (error_message) *error_message = SocketError("socket() failed");
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        if (error_message) *error_message = "invalid host: " + host;
        Close();
        return false;
    }

    if (::connect(socket_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (error_message) *error_message = SocketError("connect() failed");
        Close();
        return false;
    }

    // 设置接收超时 (5秒，用于检测断连)
    timeval timeout{};
    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    ::setsockopt(socket_fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    running_ = true;
    connected_ = true;

    // 启动心跳线程
    keepalive_thread_ = std::thread(&FileClient::KeepAliveLoop, this);

    std::cout << "[lpd_client] connected to " << host << ":" << port
              << ", waiting for files..." << std::endl;
    return true;
}

bool FileClient::ReceiveFile(const std::string& output_dir, std::string* received_path,
                              std::string* error_message) {
    if (socket_fd_ < 0 || !connected_.load()) {
        if (error_message) *error_message = "not connected";
        return false;
    }

    // ---------- 1. 等待 Header ----------
    protocol::MessageHeader header;
    while (running_.load()) {
        if (!ReceiveAll(&header, sizeof(header), error_message)) {
            connected_ = false;
            return false;
        }

        if (!protocol::HasValidMagic(header)) {
            if (error_message) *error_message = "invalid protocol magic";
            connected_ = false;
            return false;
        }

        auto msg_type = static_cast<protocol::MessageType>(header.message_type);

        if (msg_type == protocol::MessageType::kKeepAlive) {
            // 服务器心跳回包，忽略
            continue;
        }

        if (msg_type == protocol::MessageType::kBye) {
            std::cout << "[lpd_client] server sent bye, disconnecting" << std::endl;
            connected_ = false;
            return false;
        }

        if (msg_type == protocol::MessageType::kFileTransfer) {
            if (header.payload_length < sizeof(protocol::FileMeta)) {
                if (error_message)
                    *error_message = "payload too small for FileMeta";
                return false;
            }
            if (header.payload_length > protocol::kMaxPayloadLength) {
                if (error_message)
                    *error_message = "payload exceeds max length";
                return false;
            }
            break;  // 开始接收文件
        }

        // 未知消息类型，跳过
        std::cerr << "[lpd_client] unknown message type: " << header.message_type
                  << ", skipping" << std::endl;
    }

    if (!running_.load()) return false;

    // ---------- 2. 读取 FileMeta ----------
    protocol::FileMeta meta;
    if (!ReceiveAll(&meta, sizeof(meta), error_message)) {
        connected_ = false;
        return false;
    }

    std::uint32_t payload_consumed = sizeof(meta);

    // 验证 meta 合理性
    if (meta.name_len == 0 || meta.name_len > protocol::kMaxFileNameLength) {
        if (error_message) *error_message = "invalid file name length: " +
                                             std::to_string(meta.name_len);
        return false;
    }

    if (static_cast<std::uint64_t>(meta.name_len) + meta.file_size >
        header.payload_length - sizeof(meta)) {
        if (error_message) *error_message = "file size exceeds payload";
        return false;
    }

    // ---------- 3. 读取文件名 ----------
    std::vector<char> name_buf(meta.name_len + 1, 0);
    if (!ReceiveAll(name_buf.data(), meta.name_len, error_message)) {
        connected_ = false;
        return false;
    }
    payload_consumed += meta.name_len;

    std::string file_name(name_buf.data(), meta.name_len);

    // 安全检查：文件名只保留 basename，防止路径穿越
    std::size_t last_slash = file_name.find_last_of("/\\");
    if (last_slash != std::string::npos) {
        file_name = file_name.substr(last_slash + 1);
    }

    // ---------- 4. 创建输出目录 ----------
    if (!MkdirRecursive(output_dir)) {
        if (error_message) *error_message = "failed to create output dir: " + output_dir;
        return false;
    }

    std::string save_path = output_dir + "/" + file_name;
    if (received_path) *received_path = save_path;

    // ---------- 5. 接收文件内容，逐块写入 ----------
    std::ofstream out(save_path, std::ios::binary);
    if (!out.is_open()) {
        if (error_message) *error_message = "failed to open output file: " + save_path;
        return false;
    }

    constexpr std::size_t kChunkSize = 64 * 1024;  // 64KB 块
    std::vector<char> chunk(kChunkSize);
    std::uint64_t remaining = meta.file_size;
    auto start_time = std::chrono::steady_clock::now();

    while (remaining > 0 && running_.load()) {
        std::size_t to_read = (remaining < kChunkSize) ? remaining : kChunkSize;
        if (!ReceiveAll(chunk.data(), to_read, error_message)) {
            connected_ = false;
            out.close();
            std::remove(save_path.c_str());
            return false;
        }
        out.write(chunk.data(), static_cast<std::streamsize>(to_read));
        if (!out.good()) {
            if (error_message) *error_message = "write failed: " + save_path;
            out.close();
            connected_ = false;
            return false;
        }
        remaining -= to_read;
    }

    out.close();

    if (!running_.load()) return false;

    // ---------- 6. 跳过剩余填充字节 ----------
    std::uint64_t remaining_payload =
        header.payload_length - sizeof(meta) - meta.name_len - meta.file_size;
    while (remaining_payload > 0 && running_.load()) {
        std::size_t to_read = (remaining_payload < kChunkSize) ?
                              static_cast<std::size_t>(remaining_payload) : kChunkSize;
        if (!ReceiveAll(chunk.data(), to_read, error_message)) {
            connected_ = false;
            return false;
        }
        remaining_payload -= to_read;
    }

    // ---------- 7. 统计 ----------
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - start_time).count();
    if (elapsed == 0) elapsed = 1;

    files_received_++;
    total_bytes_ += meta.file_size;

    std::cout << "[" << TimestampStr() << "] received: " << file_name
              << " (" << FormatSize(meta.file_size) << ")"
              << " in " << (elapsed / 1000.0) << "s"
              << " (" << FormatSize(static_cast<std::uint64_t>(
                       meta.file_size * 1000.0 / elapsed)) << "/s)"
              << std::endl;

    return true;
}

void FileClient::Close() {
    running_ = false;

    if (socket_fd_ >= 0) {
        ::shutdown(socket_fd_, SHUT_RDWR);
    }

    if (keepalive_thread_.joinable()) {
        keepalive_thread_.join();
    }

    if (socket_fd_ >= 0) {
        ::close(socket_fd_);
        socket_fd_ = -1;
    }

    connected_ = false;
}

bool FileClient::ReceiveAll(void* buffer, std::size_t length, std::string* error_message) {
    auto* buf = static_cast<char*>(buffer);
    std::size_t received = 0;
    int consecutive_timeouts = 0;
    constexpr int kMaxTimeouts = 6;  // 6 * 5s = 30s 超时

    while (received < length) {
        ssize_t n = ::recv(socket_fd_, buf + received, length - received, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (++consecutive_timeouts >= kMaxTimeouts) {
                    if (error_message) *error_message = "receive timed out";
                    return false;
                }
                // 检查连接是否还存在
                if (!running_.load()) return false;
                continue;
            }
            if (error_message) *error_message = SocketError("recv() failed");
            return false;
        }
        if (n == 0) {
            if (error_message) *error_message = "server closed connection";
            return false;
        }
        received += static_cast<std::size_t>(n);
        consecutive_timeouts = 0;
    }
    return true;
}

bool FileClient::SendKeepAlive() {
    protocol::MessageHeader header{};
    protocol::FillMagic(header.head_id);
    header.message_type = static_cast<std::uint16_t>(protocol::MessageType::kKeepAlive);
    header.sub_type = 0;
    header.payload_length = 0;

    ssize_t n = ::send(socket_fd_, &header, sizeof(header), MSG_NOSIGNAL);
    return n == static_cast<ssize_t>(sizeof(header));
}

void FileClient::KeepAliveLoop() {
    while (running_.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(keepalive_interval_sec_));
        if (!running_.load()) break;
        if (!SendKeepAlive()) {
            if (running_.load()) {
                std::cerr << "[lpd_client] keepalive failed, connection lost" << std::endl;
            }
            connected_ = false;
            running_ = false;
            break;
        }
    }
}

}  // namespace lpd
