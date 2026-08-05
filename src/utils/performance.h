/**
 * @file performance.h
 * @brief 全局性能统计收集器 — 线程安全单例
 *
 * 统计指标:
 *   - 采集延迟: 采集一帧到推入 FrameBuffer 的耗时 (ms)
 *   - 推理延迟: 单帧 NPU 推理 + 后处理耗时 (ms)
 *   - 推理吞吐: WATCH/ALERT 状态下每秒处理帧数 (含跳帧)
 *   - 录制延迟: 收到帧到 MP4 封装完成耗时 (ms)
 *
 * 用法:
 *   StatsCollector& stats = StatsCollector::instance();
 *   stats.recordCaptureLatency(ch, ms);
 *   stats.recordInferenceLatency(ms);
 *   stats.recordRecordLatency(ms);
 *   stats.tickWatchFrame();   // WATCH 模式每收到一个推理结果计数
 *   stats.tickAlertFrame();   // ALERT 模式每收到一个推理结果计数
 *   stats.saveToFile("log/2025-08-05.log");
 *
 * 参考: mulcamera_capture/include/performance_monitor.hpp
 */

#ifndef LOW_POWER_PERFORMANCE_H
#define LOW_POWER_PERFORMANCE_H

#include <chrono>
#include <vector>
#include <string>
#include <mutex>
#include <algorithm>
#include <numeric>
#include <cmath>
#include <cstdio>
#include <sys/stat.h>
#include <sys/types.h>

namespace lpd {

class StatsCollector {
public:
    static StatsCollector& instance() {
        static StatsCollector inst;
        return inst;
    }

    // ================================================================
    // 采集延迟 (采集一帧 → 推入 FrameBuffer)
    // ================================================================
    void recordCaptureLatency(int /*channel*/, double ms) {
        std::lock_guard<std::mutex> lock(mutex_);
        capture_latencies_.push_back(ms);
    }

    // ================================================================
    // 推理延迟 (NPU 推理 + 后处理)
    // ================================================================
    void recordInferenceLatency(double ms) {
        std::lock_guard<std::mutex> lock(mutex_);
        infer_latencies_.push_back(ms);
    }

    // ================================================================
    // 状态时间追踪 (由 Pipeline 在状态切换时调用)
    // ================================================================
    void enterWatch() {
        std::lock_guard<std::mutex> lock(mutex_);
        // 关闭 ALERT 计时，累计 ALERT 时长
        if (alert_active_) {
            auto now = std::chrono::steady_clock::now();
            alert_elapsed_ms_ += std::chrono::duration<double, std::milli>(
                now - state_enter_time_).count();
            alert_active_ = false;
        }
        if (!watch_active_) {
            state_enter_time_ = std::chrono::steady_clock::now();
            watch_active_ = true;
        }
    }

    void enterAlert() {
        std::lock_guard<std::mutex> lock(mutex_);
        // 关闭 WATCH 计时，累计 WATCH 时长
        if (watch_active_) {
            auto now = std::chrono::steady_clock::now();
            watch_elapsed_ms_ += std::chrono::duration<double, std::milli>(
                now - state_enter_time_).count();
            watch_active_ = false;
        }
        if (!alert_active_) {
            state_enter_time_ = std::chrono::steady_clock::now();
            alert_active_ = true;
        }
    }

    // ================================================================
    // 推理吞吐: WATCH / ALERT 帧计数
    // ================================================================
    void tickWatchFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        watch_frames_++;
    }

    void tickAlertFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        alert_frames_++;
    }

    // ================================================================
    // 丢帧统计: 采集推入 FrameBuffer 但被覆盖/丢弃的帧
    // ================================================================
    void recordDroppedFrame() {
        std::lock_guard<std::mutex> lock(mutex_);
        dropped_frames_++;
    }

    // ================================================================
    // 录制延迟 (收到帧 → MP4 封装)
    // ================================================================
    void recordRecordLatency(double ms) {
        std::lock_guard<std::mutex> lock(mutex_);
        record_latencies_.push_back(ms);
    }

    // ================================================================
    // 输出统计信息
    // ================================================================

    /// 打印到 stderr (程序退出时调用)
    void printStats() {
        std::lock_guard<std::mutex> lock(mutex_);
        fprintf(stderr, "\n");
        fprintf(stderr, "╔══════════════════════════════════════════════════════════╗\n");
        fprintf(stderr, "║            Performance Statistics (性能统计)              ║\n");
        fprintf(stderr, "╚══════════════════════════════════════════════════════════╝\n");

        // --- 采集延迟 ---
        if (!capture_latencies_.empty()) {
            auto [avg, p50, p95, p99, min_v, max_v] = computeStats(capture_latencies_);
            fprintf(stderr, "\n── 采集模块 (Capture → FrameBuffer) ──\n");
            fprintf(stderr, "  采样数 : %zu 帧\n", capture_latencies_.size());
            fprintf(stderr, "  平均   : %.2f ms\n", avg);
            fprintf(stderr, "  P50    : %.2f ms\n", p50);
            fprintf(stderr, "  P95    : %.2f ms\n", p95);
            fprintf(stderr, "  P99    : %.2f ms\n", p99);
            fprintf(stderr, "  最小   : %.2f ms\n", min_v);
            fprintf(stderr, "  最大   : %.2f ms\n", max_v);
        } else {
            fprintf(stderr, "\n── 采集模块 ── 无数据\n");
        }

        // --- 推理延迟 ---
        if (!infer_latencies_.empty()) {
            auto [avg, p50, p95, p99, min_v, max_v] = computeStats(infer_latencies_);
            fprintf(stderr, "\n── 推理模块 (NPU 推理 + 后处理) ──\n");
            fprintf(stderr, "  采样数 : %zu 帧\n", infer_latencies_.size());
            fprintf(stderr, "  平均   : %.2f ms\n", avg);
            fprintf(stderr, "  P50    : %.2f ms\n", p50);
            fprintf(stderr, "  P95    : %.2f ms\n", p95);
            fprintf(stderr, "  P99    : %.2f ms\n", p99);
            fprintf(stderr, "  最小   : %.2f ms\n", min_v);
            fprintf(stderr, "  最大   : %.2f ms\n", max_v);
        } else {
            fprintf(stderr, "\n── 推理模块 ── 无数据\n");
        }

        // --- 推理吞吐 (WATCH / ALERT FPS) ---
        {
            auto [watch_s, alert_s] = stateElapsedSeconds();
            double total_s = watch_s + alert_s;
            double watch_fps = (watch_s > 0) ? (watch_frames_ / watch_s) : 0.0;
            double alert_fps = (alert_s > 0) ? (alert_frames_ / alert_s) : 0.0;
            double total_fps = (total_s > 0) ? ((watch_frames_ + alert_frames_) / total_s) : 0.0;
            fprintf(stderr, "\n── 推理吞吐 (FPS) ──\n");
            fprintf(stderr, "  WATCH 时长 : %.1f 秒, %lld 帧, %.2f fps (含跳帧)\n",
                    watch_s, (long long)watch_frames_, watch_fps);
            fprintf(stderr, "  ALERT 时长 : %.1f 秒, %lld 帧, %.2f fps\n",
                    alert_s, (long long)alert_frames_, alert_fps);
            fprintf(stderr, "  总运行时间 : %.1f 秒, 总计 %lld 帧, %.2f fps\n",
                    total_s, (long long)(watch_frames_ + alert_frames_), total_fps);
        }

        // --- 丢帧统计 ---
        {
            fprintf(stderr, "\n── 丢帧统计 (FrameBuffer 溢出) ──\n");
            fprintf(stderr, "  丢弃帧数 : %lld\n", (long long)dropped_frames_);
            int64_t total_captured = capture_latencies_.size() + dropped_frames_;
            if (total_captured > 0) {
                fprintf(stderr, "  采集总量 : %lld, 丢弃率 : %.1f%%\n",
                        (long long)total_captured,
                        100.0 * dropped_frames_ / total_captured);
            }
        }

        // --- 录制延迟 ---
        if (!record_latencies_.empty()) {
            auto [avg, p50, p95, p99, min_v, max_v] = computeStats(record_latencies_);
            fprintf(stderr, "\n── 录制模块 (收到帧 → MP4 封装) ──\n");
            fprintf(stderr, "  采样数 : %zu 帧\n", record_latencies_.size());
            fprintf(stderr, "  平均   : %.2f ms\n", avg);
            fprintf(stderr, "  P50    : %.2f ms\n", p50);
            fprintf(stderr, "  P95    : %.2f ms\n", p95);
            fprintf(stderr, "  P99    : %.2f ms\n", p99);
            fprintf(stderr, "  最小   : %.2f ms\n", min_v);
            fprintf(stderr, "  最大   : %.2f ms\n", max_v);
        } else {
            fprintf(stderr, "\n── 录制模块 ── 无数据\n");
        }

        fprintf(stderr, "\n╚══════════════════════════════════════════════════════════╝\n");
    }

    /// 保存到日志文件
    void saveToFile(const std::string& filepath) {
        std::lock_guard<std::mutex> lock(mutex_);

        // 确保 log 目录存在
        std::string dir = filepath.substr(0, filepath.find_last_of('/'));
        if (!dir.empty()) {
            struct stat st;
            if (stat(dir.c_str(), &st) != 0) {
                mkdir(dir.c_str(), 0755);
            }
        }

        FILE* fp = fopen(filepath.c_str(), "w");
        if (!fp) {
            fprintf(stderr, "[StatsCollector] 无法创建日志文件: %s\n", filepath.c_str());
            return;
        }

        fprintf(fp, "Low Power Detection System - Performance Report\n");
        fprintf(fp, "================================================\n\n");

        // 采集延迟
        if (!capture_latencies_.empty()) {
            auto [avg, p50, p95, p99, min_v, max_v] = computeStats(capture_latencies_);
            fprintf(fp, "[采集模块] Capture → FrameBuffer\n");
            fprintf(fp, "  samples: %zu\n", capture_latencies_.size());
            fprintf(fp, "  avg:     %.2f ms\n", avg);
            fprintf(fp, "  p50:     %.2f ms\n", p50);
            fprintf(fp, "  p95:     %.2f ms\n", p95);
            fprintf(fp, "  p99:     %.2f ms\n", p99);
            fprintf(fp, "  min:     %.2f ms\n", min_v);
            fprintf(fp, "  max:     %.2f ms\n\n", max_v);
        }

        // 推理延迟
        if (!infer_latencies_.empty()) {
            auto [avg, p50, p95, p99, min_v, max_v] = computeStats(infer_latencies_);
            fprintf(fp, "[推理模块] NPU 推理 + 后处理 延迟\n");
            fprintf(fp, "  samples: %zu\n", infer_latencies_.size());
            fprintf(fp, "  avg:     %.2f ms\n", avg);
            fprintf(fp, "  p50:     %.2f ms\n", p50);
            fprintf(fp, "  p95:     %.2f ms\n", p95);
            fprintf(fp, "  p99:     %.2f ms\n", p99);
            fprintf(fp, "  min:     %.2f ms\n", min_v);
            fprintf(fp, "  max:     %.2f ms\n\n", max_v);
        }

        // 推理吞吐
        {
            auto [watch_s, alert_s] = stateElapsedSeconds();
            double total_s = watch_s + alert_s;
            double watch_fps = (watch_s > 0) ? (watch_frames_ / watch_s) : 0.0;
            double alert_fps = (alert_s > 0) ? (alert_frames_ / alert_s) : 0.0;
            double total_fps = (total_s > 0) ? ((watch_frames_ + alert_frames_) / total_s) : 0.0;
            fprintf(fp, "[推理模块] 吞吐量 (FPS)\n");
            fprintf(fp, "  watch_time:    %.1f s\n", watch_s);
            fprintf(fp, "  watch_frames:  %lld (%.2f fps, 含跳帧)\n",
                    (long long)watch_frames_, watch_fps);
            fprintf(fp, "  alert_time:    %.1f s\n", alert_s);
            fprintf(fp, "  alert_frames:  %lld (%.2f fps)\n",
                    (long long)alert_frames_, alert_fps);
            fprintf(fp, "  total_runtime: %.1f s\n", total_s);
            fprintf(fp, "  total_frames:  %lld (%.2f fps)\n\n",
                    (long long)(watch_frames_ + alert_frames_), total_fps);
        }

        // 丢帧统计
        {
            int64_t total_captured = capture_latencies_.size() + dropped_frames_;
            fprintf(fp, "[丢帧统计] FrameBuffer 溢出丢弃\n");
            fprintf(fp, "  dropped:  %lld\n", (long long)dropped_frames_);
            fprintf(fp, "  captured: %lld", (long long)total_captured);
            if (total_captured > 0) {
                fprintf(fp, " (drop_rate: %.1f%%)\n",
                        100.0 * dropped_frames_ / total_captured);
            } else {
                fprintf(fp, "\n");
            }
            fprintf(fp, "\n");
        }

        // 录制延迟
        if (!record_latencies_.empty()) {
            auto [avg, p50, p95, p99, min_v, max_v] = computeStats(record_latencies_);
            fprintf(fp, "[录制模块] 收到帧 → MP4 封装\n");
            fprintf(fp, "  samples: %zu\n", record_latencies_.size());
            fprintf(fp, "  avg:     %.2f ms\n", avg);
            fprintf(fp, "  p50:     %.2f ms\n", p50);
            fprintf(fp, "  p95:     %.2f ms\n", p95);
            fprintf(fp, "  p99:     %.2f ms\n", p99);
            fprintf(fp, "  min:     %.2f ms\n", min_v);
            fprintf(fp, "  max:     %.2f ms\n\n", max_v);
        }

        fclose(fp);
        fprintf(stderr, "[StatsCollector] 性能统计已保存: %s\n", filepath.c_str());
    }

    /// 重置所有数据
    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        capture_latencies_.clear();
        infer_latencies_.clear();
        record_latencies_.clear();
        watch_frames_ = 0;
        alert_frames_ = 0;
        dropped_frames_ = 0;
        watch_elapsed_ms_ = 0.0;
        alert_elapsed_ms_ = 0.0;
        watch_active_ = false;
        alert_active_ = false;
    }

private:
    StatsCollector() = default;

    struct StatsResult {
        double avg, p50, p95, p99, min, max;
    };

    static StatsResult computeStats(std::vector<double>& samples) {
        if (samples.empty()) return {0, 0, 0, 0, 0, 0};

        std::sort(samples.begin(), samples.end());

        double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
        double avg = sum / static_cast<double>(samples.size());
        double min_v = samples.front();
        double max_v = samples.back();

        size_t n = samples.size();
        double p50 = samples[static_cast<size_t>(n * 0.50)];
        double p95 = samples[static_cast<size_t>(n * 0.95)];
        double p99 = samples[static_cast<size_t>(n * 0.99)];

        return {avg, p50, p95, p99, min_v, max_v};
    }

    /// 返回 (watch_seconds, alert_seconds)，包含当前活跃状态的未累计时间
    std::pair<double, double> stateElapsedSeconds() const {
        double watch_s = watch_elapsed_ms_ / 1000.0;
        double alert_s = alert_elapsed_ms_ / 1000.0;
        auto now = std::chrono::steady_clock::now();
        if (watch_active_) {
            watch_s += std::chrono::duration<double>(now - state_enter_time_).count();
        }
        if (alert_active_) {
            alert_s += std::chrono::duration<double>(now - state_enter_time_).count();
        }
        return {watch_s, alert_s};
    }

    std::mutex mutex_;

    // 采集延迟样本 (ms)
    std::vector<double> capture_latencies_;

    // 推理延迟样本 (ms)
    std::vector<double> infer_latencies_;

    // 帧计数 (用于 FPS)
    int64_t watch_frames_ = 0;
    int64_t alert_frames_ = 0;

    // 状态时间追踪
    bool watch_active_ = false;
    bool alert_active_ = false;
    std::chrono::steady_clock::time_point state_enter_time_;
    double watch_elapsed_ms_ = 0.0;
    double alert_elapsed_ms_ = 0.0;

    // 丢帧统计
    int64_t dropped_frames_ = 0;

    // 录制延迟样本 (ms)
    std::vector<double> record_latencies_;
};

/**
 * @brief RAII 计时器 — 析构时自动记录延迟
 *
 * 用法:
 *   {
 *       ScopedTimer timer([](double ms) {
 *           StatsCollector::instance().recordCaptureLatency(0, ms);
 *       });
 *       // ... 被计时的代码 ...
 *   }  // 析构时自动调用回调
 */
class ScopedTimer {
public:
    using Callback = std::function<void(double ms)>;

    explicit ScopedTimer(Callback cb) : cb_(std::move(cb)) {
        start_ = std::chrono::steady_clock::now();
    }

    ~ScopedTimer() {
        if (cb_) {
            auto end = std::chrono::steady_clock::now();
            double ms = std::chrono::duration<double, std::milli>(end - start_).count();
            cb_(ms);
        }
    }

    /// 提前结束并返回耗时 (ms)，阻止析构时再次回调
    double elapsed() {
        auto end = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(end - start_).count();
        cb_ = nullptr;  // 阻止析构回调
        return ms;
    }

    // 禁止拷贝
    ScopedTimer(const ScopedTimer&) = delete;
    ScopedTimer& operator=(const ScopedTimer&) = delete;

private:
    std::chrono::steady_clock::time_point start_;
    Callback cb_;
};

} // namespace lpd

#endif // LOW_POWER_PERFORMANCE_H
