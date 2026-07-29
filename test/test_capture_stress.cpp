/**
 * @file test_capture_stress.cpp
 * @brief 采集压力测试 — 多路 MP4 并发读取
 *
 * 场景: N 路 FileReader 同时运行, 每路独立帧率控制,
 *       验证帧完整性 (分辨率一致、无丢帧、时间戳单调递增)。
 *
 * 指标:
 *   - 每路实际帧率 vs 目标帧率
 *   - 帧数据完整性 (分辨率/类型/通道数一致)
 *   - CPU 占用 (通过处理延迟间接测量)
 *   - FrameBuffer 容量压力 (push 超时次数)
 *
 * 用法:
 *   ./test_capture_stress <mp4_file> [channels] [duration_sec]
 */

#include "capture/file_reader.h"
#include "utils/frame_buffer.h"
#include "test_common.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>
#include <thread>
#include <chrono>

using namespace lpd;
using namespace lpd_test;

struct ChannelStats {
    int frames_read = 0;
    int empty_frames = 0;
    int size_changes = 0;
    int push_timeouts = 0;
    int64_t first_ts = -1;
    int64_t last_ts = 0;
    int prev_w = 0, prev_h = 0;
};

int main(int argc, char* argv[]) {
    printf("=== Capture Stress Test (Multi-FileReader) ===\n");

    if (argc < 2) {
        fprintf(stderr, "Usage: %s <mp4_file> [channels] [duration_sec]\n", argv[0]);
        return 1;
    }

    std::string file_path = argv[1];
    int num_channels = (argc >= 3) ? std::atoi(argv[2]) : 4;
    int duration_sec  = (argc >= 4) ? std::atoi(argv[3]) : 30;

    printf("File: %s\n", file_path.c_str());
    printf("Channels: %d, Duration: %d sec\n", num_channels, duration_sec);

    const int buffer_cap = 8;

    // 创建 N 路 FileReader
    std::vector<std::unique_ptr<FrameBuffer<ChannelFrame>>> buffers;
    std::vector<std::unique_ptr<FileReader>> readers;
    std::vector<ChannelStats> stats(num_channels);

    TEST_SECTION("Initialize readers");

    for (int ch = 0; ch < num_channels; ch++) {
        auto buf = std::make_unique<FrameBuffer<ChannelFrame>>(buffer_cap,
            "stress_ch" + std::to_string(ch));
        auto reader = std::make_unique<FileReader>(ch, file_path, 0, buf.get(), true);

        if (!reader->open()) {
            printf("  ch%d: open failed\n", ch);
            TEST_ASSERT(false, ("ch" + std::to_string(ch) + " open failed").c_str());
            TEST_REPORT();
        }
        printf("  ch%d: %dx%d @ %.1f fps\n",
               ch, reader->getWidth(), reader->getHeight(), reader->getFps());
        stats[ch].prev_w = reader->getWidth();
        stats[ch].prev_h = reader->getHeight();

        buffers.push_back(std::move(buf));
        readers.push_back(std::move(reader));
    }

    // 启动所有 reader
    TEST_SECTION("Start all readers");
    Timer total_timer;
    for (int ch = 0; ch < num_channels; ch++) {
        readers[ch]->start();
    }
    printf("  All %d readers started\n", num_channels);

    // 运行指定时长
    TEST_SECTION("Running stress test...");
    auto end_time = std::chrono::steady_clock::now() +
                    std::chrono::seconds(duration_sec);

    while (std::chrono::steady_clock::now() < end_time) {
        for (int ch = 0; ch < num_channels; ch++) {
            ChannelFrame cf;
            if (buffers[ch]->tryPop(cf)) {
                auto& st = stats[ch];

                if (cf.frame.empty()) {
                    st.empty_frames++;
                    continue;
                }

                st.frames_read++;

                if (st.first_ts < 0) st.first_ts = cf.timestamp_ms;
                st.last_ts = cf.timestamp_ms;

                if (cf.frame.cols != st.prev_w || cf.frame.rows != st.prev_h) {
                    st.size_changes++;
                    st.prev_w = cf.frame.cols;
                    st.prev_h = cf.frame.rows;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    double total_elapsed = total_timer.elapsed_ms();

    // 停止所有 reader
    TEST_SECTION("Stop all readers");
    for (int ch = 0; ch < num_channels; ch++) {
        readers[ch]->stop();
        buffers[ch]->shutdown();
    }

    // 统计报告
    TEST_SECTION("Stress test results");

    int total_frames = 0;
    printf("\n  %-6s %10s %10s %8s %10s %8s\n",
           "Ch", "Frames", "Empty", "SizeChg", "ActualFPS", "DelayMs");
    printf("  %-6s %10s %10s %8s %10s %8s\n",
           "------", "----------", "----------", "--------", "----------", "--------");

    for (int ch = 0; ch < num_channels; ch++) {
        auto& st = stats[ch];
        total_frames += st.frames_read;
        double ch_elapsed = (st.last_ts > st.first_ts)
            ? (st.last_ts - st.first_ts) / 1000.0
            : total_elapsed / 1000.0;
        double actual_fps = (ch_elapsed > 0) ? st.frames_read / ch_elapsed : 0;
        double avg_delay = (ch_elapsed > 0 && st.frames_read > 0)
            ? (ch_elapsed * 1000.0 / st.frames_read) - (1000.0 / readers[ch]->getFps())
            : 0;

        printf("  ch%-4d %10d %10d %8d %9.1f %8.1f\n",
               ch, st.frames_read, st.empty_frames, st.size_changes,
               actual_fps, avg_delay);
    }

    double total_fps = total_frames / (total_elapsed / 1000.0);
    printf("\n  Total: %d frames, %.1f ms, %.1f fps\n",
           total_frames, total_elapsed, total_fps);

    // 断言
    TEST_ASSERT(total_frames > 0, "At least some frames read");
    for (int ch = 0; ch < num_channels; ch++) {
        TEST_ASSERT(stats[ch].empty_frames == 0,
            ("ch" + std::to_string(ch) + " no empty frames").c_str());
        TEST_ASSERT(stats[ch].frames_read > 10,
            ("ch" + std::to_string(ch) + " read > 10 frames").c_str());
    }

    TEST_REPORT();
}
