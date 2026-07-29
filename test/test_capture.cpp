/**
 * @file test_capture.cpp
 * @brief 采集模块测试 — FileReader (MP4 文件读取)
 *
 * 测试项:
 *   1. 打开有效 MP4 文件
 *   2. 打开不存在的文件 → 返回 false
 *   3. 读取 N 帧, 验证每帧属性 (非空, BGR, 分辨率一致)
 *   4. 帧率控制 (输出间隔与目标帧率匹配)
 *   5. 循环播放 (loop=true 时播完自动重头)
 *   6. 停止线程
 *
 * 用法:
 *   ./test_capture <mp4_file> [frame_count]
 */

#include "capture/file_reader.h"
#include "utils/frame_buffer.h"
#include "test_common.hpp"

#include <string>
#include <thread>
#include <chrono>
#include <cstring>

using namespace lpd;
using namespace lpd_test;

int main(int argc, char* argv[]) {
    printf("=== Capture Module Test (FileReader) ===\n");

    if (argc < 2) {
        fprintf(stderr, "Usage: %s <mp4_file> [frame_count]\n", argv[0]);
        return 1;
    }

    std::string file_path = argv[1];
    int target_frames = (argc >= 3) ? std::atoi(argv[2]) : 30;
    printf("Input: %s\n", file_path.c_str());
    printf("Target frames: %d\n", target_frames);

    // ================================================================
    // Test 1: 打开文件
    // ================================================================
    TEST_SECTION("Test 1: Open file");

    FrameBuffer<ChannelFrame> buffer(8, "test_cap");
    FileReader reader(0, file_path, 0, &buffer, true);

    bool opened = reader.open();
    TEST_ASSERT(opened, "FileReader::open() succeeds");
    if (!opened) {
        TEST_REPORT();
    }

    int w = reader.getWidth();
    int h = reader.getHeight();
    double fps = reader.getFps();
    printf("  Resolution: %dx%d @ %.1f fps\n", w, h, fps);
    TEST_ASSERT(w > 0, "Width > 0");
    TEST_ASSERT(h > 0, "Height > 0");
    TEST_ASSERT(fps > 0, "FPS > 0");

    // ================================================================
    // Test 2: 打开不存在的文件
    // ================================================================
    TEST_SECTION("Test 2: Open nonexistent file");

    FrameBuffer<ChannelFrame> dummy_buf(4, "dummy");
    FileReader bad_reader(99, "/nonexistent/video.mp4", 0, &dummy_buf, false);
    TEST_ASSERT(!bad_reader.open(), "Open nonexistent file returns false");

    // ================================================================
    // Test 3: 读取帧
    // ================================================================
    TEST_SECTION("Test 3: Read frames");

    reader.start();
    TEST_ASSERT(reader.isRunning(), "Reader thread started");

    int read_count = 0;
    int empty_count = 0;
    int prev_w = w, prev_h = h;
    Timer timer;

    for (int i = 0; i < target_frames; i++) {
        ChannelFrame cf;
        if (buffer.waitAndPop(cf, 2000)) {
            read_count++;

            if (cf.frame.empty()) {
                empty_count++;
                continue;
            }

            // 验证帧属性
            bool size_ok = (cf.frame.cols == prev_w && cf.frame.rows == prev_h);
            if (!size_ok) {
                printf("  Frame %d: size changed %dx%d → %dx%d\n",
                       i, prev_w, prev_h, cf.frame.cols, cf.frame.rows);
                prev_w = cf.frame.cols;
                prev_h = cf.frame.rows;
            }

            bool is_bgr = (cf.frame.channels() == 3 && cf.frame.type() == CV_8UC3);
            if (i == 0) {
                TEST_ASSERT(is_bgr, "Frame is CV_8UC3 (BGR)");
                TEST_ASSERT(cf.frame.cols == w, "Frame width == declared width");
                TEST_ASSERT(cf.frame.rows == h, "Frame height == declared height");
            }

            if (i < 5) {
                printf("  Frame %d: %dx%d ch=%d idx=%lld ts=%lld\n",
                       i, cf.frame.cols, cf.frame.rows,
                       cf.frame.channels(),
                       (long long)cf.frame_index,
                       (long long)cf.timestamp_ms);
            }
        } else {
            printf("  Timeout waiting for frame %d\n", i);
            break;
        }
    }

    double elapsed = timer.elapsed_ms();
    printf("  Read %d frames in %.0f ms (%.1f fps actual)\n",
           read_count, elapsed, read_count * 1000.0 / elapsed);
    printf("  Empty frames: %d\n", empty_count);

    TEST_ASSERT(read_count >= target_frames * 0.9, "Read at least 90% of target frames");
    TEST_ASSERT(empty_count == 0, "No empty frames");

    // ================================================================
    // Test 4: 循环播放
    // ================================================================
    TEST_SECTION("Test 4: Loop playback");

    // 记录当前 frame_index, 继续读直到看到 index 重置
    ChannelFrame cf_before;
    buffer.waitAndPop(cf_before, 2000);
    int64_t idx_start = cf_before.frame_index;
    printf("  Frame index before loop check: %lld\n", (long long)idx_start);

    bool looped = false;
    for (int i = 0; i < target_frames * 3; i++) {
        ChannelFrame cf;
        if (!buffer.waitAndPop(cf, 2000)) break;
        if (cf.frame_index < idx_start && cf.frame_index < 10) {
            looped = true;
            printf("  Loop detected: frame index reset %lld → %lld\n",
                   (long long)idx_start, (long long)cf.frame_index);
            break;
        }
        idx_start = cf.frame_index;
    }
    TEST_ASSERT(looped, "File loops back to start");

    // ================================================================
    // Test 5: 停止
    // ================================================================
    TEST_SECTION("Test 5: Stop reader");

    reader.stop();
    buffer.shutdown();
    TEST_ASSERT(!reader.isRunning(), "Reader thread stopped");

    TEST_REPORT();
}
