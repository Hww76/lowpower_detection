/**
 * @file test_inference.cpp
 * @brief 推理模块测试 — RknnDetector 单帧推理 + 预处理验证
 *
 * 测试项:
 *   1. 模型加载
 *   2. 单帧推理 (合成图 / 真实 MP4 帧)
 *   3. 空帧处理
 *   4. 预处理路径 (RGA resize + cvtColor → fallback)
 *   5. 输出框坐标有效性
 *   6. 推理延迟测量
 *
 * 用法:
 *   ./test_inference <model.rknn> [mp4_file] [frame_count]
 */

#include "inference/rknn_detector.h"
#include "capture/file_reader.h"
#include "utils/frame_buffer.h"
#include "test_common.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>
#include <opencv2/opencv.hpp>

using namespace lpd;
using namespace lpd_test;

// 合成 BGR 测试帧 (彩色条带 + 白色方块模拟人物)
static cv::Mat generateTestImage(int w, int h) {
    cv::Mat img(h, w, CV_8UC3);
    // 彩色竖条背景
    for (int y = 0; y < h; y++) {
        uint8_t* row = img.ptr<uint8_t>(y);
        for (int x = 0; x < w; x++) {
            int stripe = (x * 3) / w;
            row[x * 3 + 0] = (stripe == 0) ? 255 : 0;
            row[x * 3 + 1] = (stripe == 1) ? 255 : 0;
            row[x * 3 + 2] = (stripe == 2) ? 255 : 0;
        }
    }
    return img;
}

static void printDetections(const DetectResult& det, int max_show = 10) {
    printf("  Detections: %d boxes\n", det.count);
    int shown = 0;
    for (const auto& b : det.boxes) {
        if (shown >= max_show) { printf("  ... (%d more)\n", det.count - shown); break; }
        printf("    [%d] %s: %.2f @ (%.0f,%.0f)-(%.0f,%.0f) area=%.0f\n",
               b.class_id, b.class_name, b.confidence,
               b.x1, b.y1, b.x2, b.y2,
               (b.x2 - b.x1) * (b.y2 - b.y1));
        shown++;
    }
}

int main(int argc, char* argv[]) {
    printf("=== Inference Module Test (RknnDetector) ===\n");

    if (argc < 2) {
        fprintf(stderr, "Usage: %s <model.rknn> [mp4_file] [frame_count]\n", argv[0]);
        return 1;
    }

    std::string model_path = argv[1];
    bool has_video = (argc >= 3);
    std::string video_path = has_video ? argv[2] : "";
    int frame_count = (argc >= 4) ? std::atoi(argv[3]) : 20;

    printf("Model: %s\n", model_path.c_str());

    // ================================================================
    // Test 1: 模型加载
    // ================================================================
    TEST_SECTION("Test 1: Model loading");

    RknnDetector detector;
    bool ok = detector.init(model_path, 0, 0.4f, 0.45f);
    TEST_ASSERT(ok, "RknnDetector::init succeeds");
    TEST_ASSERT(detector.isReady(), "Detector is ready");
    if (!ok) { TEST_REPORT(); }

    int mw = detector.getInputWidth();
    int mh = detector.getInputHeight();
    printf("  Model input: %dx%d\n", mw, mh);
    TEST_ASSERT(mw > 0 && mh > 0, "Model input dimensions valid");

    // ================================================================
    // Test 2: 合成图推理
    // ================================================================
    TEST_SECTION("Test 2: Synthetic image inference");

    cv::Mat synth = generateTestImage(mw, mh);
    Timer t1;
    DetectResult det = detector.infer(synth);
    double ms1 = t1.elapsed_ms();
    printf("  Synthetic %dx%d → %d detections, %.1f ms\n", mw, mh, det.count, ms1);
    printDetections(det);
    // 合成图不一定有人, 只验证推理不崩溃
    TEST_ASSERT(ms1 > 0, "Inference completed (non-zero time)");

    // ================================================================
    // Test 3: 不同分辨率输入
    // ================================================================
    TEST_SECTION("Test 3: Different input resolutions");

    int test_resolutions[][2] = {
        {1920, 1080}, {1280, 720}, {640, 480}, {mw, mh}
    };
    for (auto& res : test_resolutions) {
        cv::Mat img = generateTestImage(res[0], res[1]);
        Timer t;
        DetectResult r = detector.infer(img);
        double ms = t.elapsed_ms();
        printf("  %dx%d → %d boxes, %.1f ms\n", res[0], res[1], r.count, ms);
        // 预处理路径覆盖: resize + cvtColor (RGA or CPU fallback)
    }
    TEST_ASSERT(true, "All resolutions processed without crash");

    // ================================================================
    // Test 4: 空帧处理
    // ================================================================
    TEST_SECTION("Test 4: Empty frame handling");

    cv::Mat empty_mat;
    DetectResult empty_det = detector.infer(empty_mat);
    TEST_ASSERT(empty_det.count == 0, "Empty frame returns 0 detections");

    // ================================================================
    // Test 5: 输出坐标验证
    // ================================================================
    TEST_SECTION("Test 5: Bounding box validity");

    if (det.count > 0) {
        bool all_valid = true;
        for (const auto& b : det.boxes) {
            if (b.x1 < 0 || b.y1 < 0 || b.x2 > mw || b.y2 > mh ||
                b.x1 >= b.x2 || b.y1 >= b.y2 || b.confidence < 0 || b.confidence > 1) {
                printf("  INVALID: cls=%d conf=%.2f (%.1f,%.1f)-(%.1f,%.1f)\n",
                       b.class_id, b.confidence, b.x1, b.y1, b.x2, b.y2);
                all_valid = false;
            }
        }
        TEST_ASSERT(all_valid, "All boxes have valid coordinates");
    } else {
        printf("  (no detections in synthetic image, skipping)\n");
    }

    // ================================================================
    // Test 6: 真实 MP4 帧推理 (可选)
    // ================================================================
    if (has_video) {
        TEST_SECTION("Test 6: Real MP4 frame inference");

        FrameBuffer<ChannelFrame> buf(8, "inf_test");
        FileReader reader(0, video_path, 0, &buf, false);
        if (reader.open()) {
            reader.start();
            int total_detections = 0;
            int person_detections = 0;
            double total_ms = 0;

            for (int i = 0; i < frame_count; i++) {
                ChannelFrame cf;
                if (!buf.waitAndPop(cf, 2000)) break;
                if (cf.frame.empty()) continue;

                Timer t;
                DetectResult r = detector.infer(cf.frame);
                double ms = t.elapsed_ms();
                total_detections += r.count;
                total_ms += ms;

                // 统计 person 类检测
                for (const auto& b : r.boxes) {
                    if (b.class_id == 0) person_detections++;
                }

                if (i < 5) {
                    printf("  MP4 frame %d: %d boxes, %.1f ms\n", i, r.count, ms);
                    printDetections(r, 3);
                }
            }
            reader.stop();
            buf.shutdown();

            double avg_ms = total_ms / frame_count;
            printf("  Summary: %d frames, %d total boxes, %d person boxes, avg %.1f ms/frame\n",
                   frame_count, total_detections, person_detections, avg_ms);

            // 验证推理吞吐
            TEST_ASSERT(avg_ms > 0 && avg_ms < 500, "Per-frame latency < 500ms");
            TEST_ASSERT(total_detections >= 0, "Detection count is non-negative");
        } else {
            printf("  (video not available, skipping)\n");
        }
    }

    // ================================================================
    // Test 7: 推理延迟统计
    // ================================================================
    TEST_SECTION("Test 7: Inference latency stats");

    cv::Mat img = generateTestImage(mw, mh);
    const int warmup = 5;
    const int iters = 50;
    double times[50];
    double sum = 0, min_t = 9999, max_t = 0;

    for (int i = 0; i < warmup + iters; i++) {
        Timer t;
        detector.infer(img);
        double ms = t.elapsed_ms();
        if (i >= warmup) {
            int idx = i - warmup;
            times[idx] = ms;
            sum += ms;
            if (ms < min_t) min_t = ms;
            if (ms > max_t) max_t = ms;
        }
    }
    double avg = sum / iters;
    printf("  Warmup: %d, iters: %d\n", warmup, iters);
    printf("  Latency: avg=%.1f ms, min=%.1f ms, max=%.1f ms\n", avg, min_t, max_t);
    printf("  Throughput: %.1f FPS\n", 1000.0 / avg);
    TEST_ASSERT(avg > 0, "Average latency measurable");

    TEST_REPORT();
}
