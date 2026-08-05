/**
 * @file frame_buffer.h
 * @brief 线程安全有界阻塞队列
 *
 * 基于 C++11 标准库实现，用于模块间数据传递。
 * 特性:
 *   - 有界队列 (bounded queue)，达到容量上限时 push 阻塞
 *   - 支持 shutdown() 优雅关闭 (唤醒所有等待线程)
 *   - 支持移动语义 (move push)
 */

#ifndef LOW_POWER_FRAME_BUFFER_H
#define LOW_POWER_FRAME_BUFFER_H

#include <condition_variable>
#include <mutex>
#include <queue>
#include <string>
#include <chrono>

namespace lpd {

template <typename T>
class FrameBuffer {
public:
    explicit FrameBuffer(size_t max_size, const std::string& name = "")
        : max_size_(max_size), name_(name), shutdown_(false) {}

    /// 禁止拷贝
    FrameBuffer(const FrameBuffer&) = delete;
    FrameBuffer& operator=(const FrameBuffer&) = delete;

    /// 移动 push — 阻塞直到有空位或 shutdown
    bool push(T&& item, int timeout_ms = -1) {
        std::unique_lock<std::mutex> lock(mtx_);
        if (timeout_ms < 0) {
            cond_not_full_.wait(lock, [this] { return queue_.size() < max_size_ || shutdown_; });
        } else {
            auto timeout = std::chrono::milliseconds(timeout_ms);
            bool has_space = cond_not_full_.wait_for(lock, timeout,
                [this] { return queue_.size() < max_size_ || shutdown_; });
            if (!has_space) return false;
        }
        if (shutdown_) return false;
        queue_.emplace(std::move(item));
        cond_not_empty_.notify_one();
        return true;
    }

    /// 拷贝 push (内部复制)
    bool push(const T& item, int timeout_ms = -1) {
        std::unique_lock<std::mutex> lock(mtx_);
        if (timeout_ms < 0) {
            cond_not_full_.wait(lock, [this] { return queue_.size() < max_size_ || shutdown_; });
        } else {
            auto timeout = std::chrono::milliseconds(timeout_ms);
            bool has_space = cond_not_full_.wait_for(lock, timeout,
                [this] { return queue_.size() < max_size_ || shutdown_; });
            if (!has_space) return false;
        }
        if (shutdown_) return false;
        queue_.push(item);
        cond_not_empty_.notify_one();
        return true;
    }

    /// 阻塞弹出 — 阻塞直到有数据或 shutdown
    bool waitAndPop(T& item, int timeout_ms = -1) {
        std::unique_lock<std::mutex> lock(mtx_);
        if (timeout_ms < 0) {
            cond_not_empty_.wait(lock, [this] { return !queue_.empty() || shutdown_; });
        } else {
            auto timeout = std::chrono::milliseconds(timeout_ms);
            bool has_data = cond_not_empty_.wait_for(lock, timeout,
                [this] { return !queue_.empty() || shutdown_; });
            if (!has_data) return false;
        }
        if (shutdown_ && queue_.empty()) return false;
        item = std::move(queue_.front());
        queue_.pop();
        cond_not_full_.notify_one();
        return true;
    }

    /// 非阻塞尝试弹出
    bool tryPop(T& item) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (queue_.empty()) return false;
        item = std::move(queue_.front());
        queue_.pop();
        cond_not_full_.notify_one();
        return true;
    }

    /// 关闭队列，唤醒所有等待线程
    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mtx_);
            shutdown_ = true;
        }
        cond_not_empty_.notify_all();
        cond_not_full_.notify_all();
    }

    size_t size() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return queue_.size();
    }

    size_t capacity() const { return max_size_; }

    bool empty() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return queue_.empty();
    }

    bool isShutdown() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return shutdown_;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mtx_);
        std::queue<T> empty;
        std::swap(queue_, empty);
        cond_not_full_.notify_all();
    }

    std::string name() const { return name_; }

private:
    mutable std::mutex mtx_;
    std::condition_variable cond_not_empty_;
    std::condition_variable cond_not_full_;
    size_t max_size_;
    std::string name_;
    bool shutdown_;
    std::queue<T> queue_;
};

} // namespace lpd

#endif // LOW_POWER_FRAME_BUFFER_H
