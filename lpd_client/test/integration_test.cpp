/**
 * @file integration_test.cpp
 * @brief lpd_client 集成测试 — 模拟 FileSender 发送文件，验证客户端接收
 *
 * 测试流程:
 *   1. 创建临时测试文件 (随机内容)
 *   2. 启动 mock server 线程 (按 LPD 协议发送文件)
 *   3. FileClient 连接并接收
 *   4. 验证文件内容一致
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../src/network/FileClient.h"
#include "../src/protocol/Protocol.h"

// ================================================================
// Mock FileSender — 模拟 lowpower_detection 的文件发送行为
// ================================================================

namespace {

/** 创建随机内容的临时文件，返回文件路径和内容 */
std::pair<std::string, std::vector<char>> CreateTempFile(const std::string& name,
                                                          std::size_t size) {
    std::string path = "/tmp/" + name;
    std::vector<char> data(size);
    std::mt19937 rng(42);
    std::uniform_int_distribution<int> dist(0, 255);
    for (auto& b : data) b = static_cast<char>(dist(rng));

    std::ofstream out(path, std::ios::binary);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
    return {path, data};
}

/** 按 LPD 协议发送文件到已连接的 socket */
bool SendFile(int client_fd, const std::string& file_path) {
    // 获取文件大小
    struct stat st;
    if (::stat(file_path.c_str(), &st) != 0) return false;

    // 提取文件名
    std::string name = file_path;
    auto pos = name.find_last_of("/\\");
    if (pos != std::string::npos) name = name.substr(pos + 1);

    // 读取文件内容
    std::ifstream file(file_path, std::ios::binary);
    std::vector<char> file_data(static_cast<std::size_t>(st.st_size));
    file.read(file_data.data(), static_cast<std::streamsize>(st.st_size));
    file.close();

    // 构建协议消息
    lpd::protocol::MessageHeader header{};
    lpd::protocol::FillMagic(header.head_id);
    header.message_type = static_cast<std::uint16_t>(
        lpd::protocol::MessageType::kFileTransfer);
    header.sub_type = 0;
    header.payload_length = static_cast<std::uint32_t>(
        sizeof(lpd::protocol::FileMeta) + name.size() + st.st_size);

    lpd::protocol::FileMeta meta{};
    meta.file_size = static_cast<std::uint64_t>(st.st_size);
    meta.name_len = static_cast<std::uint32_t>(name.size());

    // 使用 sendmsg 一次性发送 header + meta + name + data
    iovec iov[4];
    iov[0].iov_base = &header;
    iov[0].iov_len  = sizeof(header);
    iov[1].iov_base = &meta;
    iov[1].iov_len  = sizeof(meta);
    iov[2].iov_base = const_cast<char*>(name.c_str());
    iov[2].iov_len  = name.size();
    iov[3].iov_base = file_data.data();
    iov[3].iov_len  = static_cast<std::size_t>(st.st_size);

    msghdr msg{};
    msg.msg_iov = iov;
    msg.msg_iovlen = 4;

    ssize_t total = sizeof(header) + sizeof(meta) + name.size() + st.st_size;
    ssize_t sent = ::sendmsg(client_fd, &msg, MSG_NOSIGNAL);
    return sent == total;
}

/** 启动一个简单的 TCP server，accept 后发送文件，然后关闭 */
bool RunMockServer(int port, const std::string& file_path,
                   std::atomic<bool>& ready, std::atomic<bool>& done) {
    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return false;

    int reuse = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = ::htons(static_cast<std::uint16_t>(port));
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);

    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(listen_fd);
        return false;
    }
    if (::listen(listen_fd, 1) < 0) {
        ::close(listen_fd);
        return false;
    }

    ready.store(true);

    // 设置 accept 超时
    timeval timeout{};
    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    int client_fd = ::accept(listen_fd, nullptr, nullptr);
    if (client_fd < 0) {
        ::close(listen_fd);
        return false;
    }

    bool ok = SendFile(client_fd, file_path);
    ::shutdown(client_fd, SHUT_RDWR);
    ::close(client_fd);
    ::close(listen_fd);

    done.store(true);
    return ok;
}

}  // namespace

// ================================================================
// 测试用例
// ================================================================

int test_count = 0;
int pass_count = 0;
int fail_count = 0;

#define TEST_ASSERT(cond, msg) do { \
    test_count++; \
    if (cond) { pass_count++; } \
    else { fail_count++; std::cerr << "FAIL: " << msg << std::endl; return false; } \
} while(0)

bool TestReceiveSingleFile() {
    std::cout << "\n=== Test: Receive Single File ===" << std::endl;

    // 1. 创建测试文件 (1MB 随机数据)
    auto [file_path, expected_data] = CreateTempFile("lpd_test_1.bin", 1024 * 1024);
    std::cout << "  created test file: " << file_path
              << " (" << expected_data.size() << " bytes)" << std::endl;

    // 2. 启动 mock server
    const int test_port = 19200;
    std::atomic<bool> server_ready{false};
    std::atomic<bool> server_done{false};

    std::thread server_thread([&]() {
        RunMockServer(test_port, file_path, server_ready, server_done);
    });

    // 等待 server 就绪
    while (!server_ready.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::cout << "  mock server ready on port " << test_port << std::endl;

    // 3. 客户端连接并接收
    lpd::FileClient client;
    std::string error;
    TEST_ASSERT(client.Connect("127.0.0.1", test_port, &error),
                "connect: " + error);

    std::string received_path;
    TEST_ASSERT(client.ReceiveFile("/tmp/lpd_test_received", &received_path, &error),
                "receive: " + error);

    std::cout << "  received: " << received_path << std::endl;
    TEST_ASSERT(client.FilesReceived() == 1,
                "files_received=" + std::to_string(client.FilesReceived()));
    TEST_ASSERT(client.TotalBytesReceived() == expected_data.size(),
                "total_bytes=" + std::to_string(client.TotalBytesReceived()) +
                " expected=" + std::to_string(expected_data.size()));

    // 4. 验证文件内容
    std::ifstream received_file(received_path, std::ios::binary);
    std::vector<char> received_data(expected_data.size());
    received_file.read(received_data.data(),
                       static_cast<std::streamsize>(expected_data.size()));
    received_file.close();

    TEST_ASSERT(received_data == expected_data,
                "file content mismatch");

    client.Close();
    server_thread.join();

    // 清理
    std::remove(file_path.c_str());
    std::remove(received_path.c_str());

    std::cout << "  PASSED" << std::endl;
    return true;
}

bool TestReceiveMultipleFiles() {
    std::cout << "\n=== Test: Receive Multiple Files ===" << std::endl;

    const int num_files = 3;
    const int test_port = 19201;
    std::vector<std::pair<std::string, std::vector<char>>> test_files;

    for (int i = 0; i < num_files; ++i) {
        std::ostringstream name;
        name << "lpd_test_multi_" << i << ".bin";
        test_files.push_back(CreateTempFile(name.str(), 100 * 1024 + i * 50));
        std::cout << "  created: " << test_files[i].first
                  << " (" << test_files[i].second.size() << " bytes)" << std::endl;
    }

    // 启动一个 server，在同一连接上发送所有文件
    std::atomic<bool> ready{false};
    std::atomic<bool> done{false};

    std::thread server_thread([&]() {
        int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        int reuse = 1;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = ::htons(static_cast<std::uint16_t>(test_port));
        addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        ::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        ::listen(listen_fd, 1);

        ready.store(true);

        timeval timeout{};
        timeout.tv_sec = 10;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

        int client_fd = ::accept(listen_fd, nullptr, nullptr);
        if (client_fd >= 0) {
            // 在同一连接上发送所有文件
            for (int i = 0; i < num_files; ++i) {
                SendFile(client_fd, test_files[i].first);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            ::shutdown(client_fd, SHUT_RDWR);
            ::close(client_fd);
        }
        ::close(listen_fd);
        done.store(true);
    });

    while (!ready.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::cout << "  server ready, sending " << num_files << " files on one connection" << std::endl;

    lpd::FileClient client;
    std::string error;
    TEST_ASSERT(client.Connect("127.0.0.1", test_port, &error),
                "connect: " + error);

    int received_count = 0;
    for (int i = 0; i < num_files; ++i) {
        std::string received_path;
        TEST_ASSERT(client.ReceiveFile("/tmp/lpd_test_received", &received_path, &error),
                    "receive file " + std::to_string(i) + ": " + error);

        // 验证
        std::ifstream rf(received_path, std::ios::binary);
        std::vector<char> rd(test_files[i].second.size());
        rf.read(rd.data(), static_cast<std::streamsize>(rd.size()));
        rf.close();
        TEST_ASSERT(rd == test_files[i].second,
                    "file " + std::to_string(i) + " content mismatch");

        std::remove(received_path.c_str());
        received_count++;
    }

    TEST_ASSERT(received_count == num_files,
                "received " + std::to_string(received_count) +
                " expected " + std::to_string(num_files));

    client.Close();
    server_thread.join();
    for (auto& f : test_files) std::remove(f.first.c_str());

    std::cout << "  PASSED" << std::endl;
    return true;
}

bool TestInvalidMagic() {
    std::cout << "\n=== Test: Invalid Magic Handling ===" << std::endl;

    const int test_port = 19202;
    std::atomic<bool> ready{false};
    std::atomic<bool> done{false};

    // 创建测试文件
    auto [file_path, data] = CreateTempFile("lpd_test_invalid.bin", 1024);

    std::thread server_thread([&]() {
        int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        int reuse = 1;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = ::htons(static_cast<std::uint16_t>(test_port));
        addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
        ::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        ::listen(listen_fd, 1);

        ready.store(true);

        timeval timeout{};
        timeout.tv_sec = 5;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

        int client_fd = ::accept(listen_fd, nullptr, nullptr);
        if (client_fd >= 0) {
            // 发送无效魔数
            char bad_header[12] = {};
            std::memcpy(bad_header, "XXXX", 4);  // 错误魔数
            ::send(client_fd, bad_header, sizeof(bad_header), MSG_NOSIGNAL);
            ::shutdown(client_fd, SHUT_RDWR);
            ::close(client_fd);
        }
        ::close(listen_fd);
        done.store(true);
    });

    while (!ready.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    lpd::FileClient client;
    std::string error;
    TEST_ASSERT(client.Connect("127.0.0.1", test_port, &error),
                "connect: " + error);

    std::string received_path;
    // 应该失败 — 魔数不匹配
    bool result = client.ReceiveFile("/tmp/lpd_test_received", &received_path, &error);
    TEST_ASSERT(!result, "should fail on invalid magic");
    std::cout << "  expected error: " << error << std::endl;

    client.Close();
    server_thread.join();
    std::remove(file_path.c_str());

    std::cout << "  PASSED" << std::endl;
    return true;
}

// ================================================================
// main
// ================================================================

int main() {
    std::cout << "lpd_client Integration Tests" << std::endl;
    std::cout << "============================" << std::endl;

    TestReceiveSingleFile();
    TestReceiveMultipleFiles();
    TestInvalidMagic();

    std::cout << "\n============================" << std::endl;
    std::cout << "Results: " << pass_count << "/" << test_count << " PASSED";
    if (fail_count > 0) std::cout << ", " << fail_count << " FAILED";
    std::cout << std::endl;

    return fail_count > 0 ? 1 : 0;
}
