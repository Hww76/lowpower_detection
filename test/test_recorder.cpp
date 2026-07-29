/**
 * @file test_recorder.cpp
 * @brief 录像模块测试 — Recorder + MppEncoder 集成
 *
 * 测试项:
 *   1. Recorder 初始化 (创建输出目录)
 *   2. 开始录制 → 写入合成帧 → 停止录制
 *   3. 录制文件有效性 (文件存在, 大小 > 0)
 *   4. 重复开始/停止循环
 *   5. 未初始化时写入
 *   6. 不同分辨率录制
 *
 * 用法:
 *   ./test_recorder [frames] [width] [height]
 */

#include "recording/recorder.h"
#include "test_common.hpp"

#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <opencv2/opencv.hpp>

using namespace lpd;
using namespace lpd_test;

// 生成 2×2 合成测试帧
static cv::Mat generateCompositeFrame(int w, int h, int frame_idx) {
    cv::Mat comp(h, w, CV_8UC3);
    int tw = w / 2, th = h / 2;
    cv::Scalar colors[] = {
        cv::Scalar(255, 0, 0),    // 蓝 - ch0
        cv::Scalar(0, 255, 0),    // 绿 - ch1
        cv::Scalar(0, 0, 255),    // 红 - ch2
        cv::Scalar(255, 255, 0),  // 青 - ch3
    };
    for (int i = 0; i < 4; i++) {
        int x = (i % 2) * tw, y = (i / 2) * th;
        cv::Mat tile = comp(cv::Rect(x, y, tw, th));
        tile = colors[i];
        cv::putText(tile, "CH" + std::to_string(i) + " F" + std::to_string(frame_idx),
                    cv::Point(10, th / 2), cv::FONT_HERSHEY_SIMPLEX,
                    0.7, cv::Scalar(255, 255, 255), 1);
    }
    return comp;
}

// 检查文件是否存在且非空
static bool fileValid(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    return st.st_size > 0;
}

int main(int argc, char* argv[]) {
    printf("=== Recorder Module Test ===\n");

    int frames = (argc >= 2) ? std::atoi(argv[1]) : 30;
    int out_w  = (argc >= 3) ? std::atoi(argv[2]) : 1280;
    int out_h  = (argc >= 4) ? std::atoi(argv[3]) : 1080;

    printf("Config: %dx%d @ 25fps, %d frames\n", out_w, out_h, frames);

    // 配置
    AppConfig& cfg = AppConfig::getInstance();
    cfg.output_dir = "clips";
    cfg.output_width = out_w;
    cfg.output_height = out_h;
    cfg.output_fps = 25;
    cfg.stream_bitrate = 2000000;

    // ================================================================
    // Test 1: 初始化
    // ================================================================
    TEST_SECTION("Test 1: Recorder initialize");

    Recorder rec;
    bool ok = rec.initialize(cfg);
    TEST_ASSERT(ok, "Recorder::initialize succeeds");

    // ================================================================
    // Test 2: 空写 (未录制时不应崩溃)
    // ================================================================
    TEST_SECTION("Test 2: Write while not recording");

    cv::Mat frame = generateCompositeFrame(out_w, out_h, 0);
    rec.write(frame);  // 应该安全返回
    TEST_ASSERT(!rec.isRecording(), "Not recording before start");

    // ================================================================
    // Test 3: 完整录制周期
    // ================================================================
    TEST_SECTION("Test 3: Full recording cycle");

    bool started = rec.start();
    TEST_ASSERT(started, "Recorder::start succeeds");
    TEST_ASSERT(rec.isRecording(), "isRecording() == true");

    Timer timer;
    for (int i = 0; i < frames; i++) {
        cv::Mat comp = generateCompositeFrame(out_w, out_h, i);
        rec.write(comp);
    }
    double elapsed = timer.elapsed_ms();
    printf("  Wrote %d frames in %.0f ms (%.1f fps)\n",
           frames, elapsed, frames * 1000.0 / elapsed);

    std::string path = rec.stop();
    printf("  Output: %s\n", path.c_str());
    TEST_ASSERT(!path.empty(), "Stop returns non-empty path");
    TEST_ASSERT(fileValid(path), "Output file exists and non-empty");

    struct stat st;
    stat(path.c_str(), &st);
    printf("  File size: %lld bytes\n", (long long)st.st_size);
    TEST_ASSERT(st.st_size > 1000, "File size > 1KB (has actual content)");

    // ================================================================
    // Test 4: 重复录制循环
    // ================================================================
    TEST_SECTION("Test 4: Repeated start/stop cycles");

    std::vector<std::string> files;
    for (int cycle = 0; cycle < 3; cycle++) {
        bool s = rec.start();
        TEST_ASSERT(s, ("Cycle " + std::to_string(cycle) + " start").c_str());

        for (int i = 0; i < 10; i++) {
            rec.write(generateCompositeFrame(out_w, out_h, i + cycle * 100));
        }

        std::string p = rec.stop();
        files.push_back(p);
        printf("  Cycle %d: %s (%s)\n", cycle, p.c_str(),
               fileValid(p) ? "OK" : "MISSING");
        TEST_ASSERT(fileValid(p), ("Cycle " + std::to_string(cycle) + " file valid").c_str());
    }

    // 清理测试文件
    for (const auto& f : files) {
        remove(f.c_str());
    }

    // ================================================================
    // Test 5: 双次 start 防护
    // ================================================================
    TEST_SECTION("Test 5: Double start guard");

    rec.start();
    TEST_ASSERT(rec.isRecording(), "First start OK");
    bool second = rec.start();
    TEST_ASSERT(!second, "Second start rejected (already recording)");
    rec.stop();

    TEST_REPORT();
}
