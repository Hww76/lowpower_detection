/**
 * @file FileClient.h
 * @brief LPD TCP 文件接收客户端
 *
 * 连接到 lowpower_detection 的 FileSender，
 * 持续等待并接收 MP4 文件，保存到本地磁盘。
 *
 * 设计参考 Audio_Video/sclient StreamClient 的 TCP 模式。
 */

#ifndef LPD_CLIENT_FILECLIENT_H
#define LPD_CLIENT_FILECLIENT_H

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace lpd {

/**
 * 文件传输客户端
 *
 * 阻塞式连接 + 持续接收：
 *   - 连接到服务器后，循环等待文件传输消息
 *   - 收到 kFileTransfer 消息后读取文件并保存
 *   - 后台线程发送心跳保持连接
 *   - 支持 Ctrl+C 优雅退出
 */
class FileClient {
public:
    FileClient();
    ~FileClient();

    /// 禁止拷贝
    FileClient(const FileClient&) = delete;
    FileClient& operator=(const FileClient&) = delete;

    /**
     * 连接到服务器
     * @param host  服务器 IP 地址
     * @param port  服务器端口
     * @param error_message  失败时填充错误信息
     * @return 成功返回 true
     */
    bool Connect(const std::string& host, int port, std::string* error_message);

    /**
     * 阻塞等待并接收一个文件
     * @param output_dir  保存目录（自动创建）
     * @param received_path  输出：实际保存的文件路径
     * @param error_message  失败时填充错误信息
     * @return 成功返回 true，连接断开返回 false
     */
    bool ReceiveFile(const std::string& output_dir, std::string* received_path,
                     std::string* error_message);

    /** 关闭连接 */
    void Close();

    /** 是否已连接 */
    bool IsConnected() const { return connected_.load(); }

    /** 获取文件接收计数 */
    int FilesReceived() const { return files_received_.load(); }

    /** 获取总接收字节数 */
    std::uint64_t TotalBytesReceived() const { return total_bytes_.load(); }

private:
    /// 完整接收指定字节数
    bool ReceiveAll(void* buffer, std::size_t length, std::string* error_message);

    /// 发送心跳
    bool SendKeepAlive();

    /// 心跳线程循环
    void KeepAliveLoop();

    int socket_fd_ = -1;
    std::atomic<bool> connected_{false};
    std::atomic<bool> running_{false};

    std::thread keepalive_thread_;
    int keepalive_interval_sec_ = 2;

    // 统计
    std::atomic<int> files_received_{0};
    std::atomic<std::uint64_t> total_bytes_{0};
};

}  // namespace lpd

#endif  // LPD_CLIENT_FILECLIENT_H
