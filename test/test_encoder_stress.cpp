/**
 * @file test_encoder_stress.cpp
 * @brief 编码压力测试 — MppEncoder 持续编码吞吐量
 *
 * 场景: 连续编码 1000+ 帧 BGR 合成图, 测量:
 *   - 平均/最大/最小编码延迟
 *   - 总吞吐量 (fps)
 *   - 关键帧间隔 (GOP 验证)
 *   - 码率稳定性
 *
 * 用法:
 *   ./test_encoder_stress [frames] [width] [height] [bitrate_kbps]
 */

#include "utils/mpp_encoder.h"
#include "test_common.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>
#include <algorithm>
#include <numeric>
#include <cmath>
#include <opencv2/opencv.hpp>

using namespace lpd;
using namespace lpd_test;

static cv::Mat generateFrame(int w, int h, int idx) {
    cv::Mat img(h, w, CV_8UC3);
    for (int y = 0; y < h; y++) {
        uint8_t* row = img.ptr<uint8_t>(y);
        for (int x = 0; x < w; x++) {
            row[x * 3 + 0] = static_cast<uint8_t>((x + idx * 3) % 256);
            row[x * 3 + 1] = static_cast<uint8_t>((y + idx * 2) % 256);
            row[x * 3 + 2] = static_cast<uint8_t>((x + y + idx) % 256);
        }
    }
    return img;
}

int main(int argc, char* argv[]) {
    printf("=== Encoder Stress Test (MppEncoder) ===\n");

    int total_frames = (argc >= 2) ? std::atoi(argv[1]) : 1000;
    int w = (argc >= 3) ? std::atoi(argv[2]) : 1280;
    int h = (argc >= 4) ? std::atoi(argv[3]) : 720;
    int bitrate_kbps = (argc >= 5) ? std::atoi(argv[4]) : 2000;
    int fps_target = 25;

    printf("Config: %dx%d @ %d fps, %d kbps, %d frames (%.1f sec video)\n",
           w, h, fps_target, bitrate_kbps, total_frames,
           (double)total_frames / fps_target);

    // ================================================================
    // Test 1: 初始化
    // ================================================================
    TEST_SECTION("Test 1: Encoder init");
    MppEncoder enc;
    int ret = enc.init(w, h, fps_target, bitrate_kbps * 1000, 264);
    TEST_ASSERT(ret == 0, "Encoder init succeeds");

    // ================================================================
    // Test 2: 预热
    // ================================================================
    TEST_SECTION("Test 2: Warmup (10 frames)");
    uint8_t pkt[1024 * 1024];
    for (int i = 0; i < 10; i++) {
        cv::Mat f = generateFrame(w, h, i);
        int sz = sizeof(pkt);
        enc.encodeFrame(f.data, w, h, pkt, &sz);
    }
    printf("  Warmup complete\n");

    // ================================================================
    // Test 3: 持续编码
    // ================================================================
    TEST_SECTION("Test 3: Sustained encoding");

    std::vector<double> latencies;
    std::vector<int> pkt_sizes;
    std::vector<int> keyframe_indices;
    latencies.reserve(total_frames);
    pkt_sizes.reserve(total_frames);

    Timer total_timer;
    int encoded = 0;
    int errors = 0;

    for (int i = 0; i < total_frames; i++) {
        cv::Mat f = generateFrame(w, h, i);
        int sz = sizeof(pkt);

        Timer ft;
        ret = enc.encodeFrame(f.data, w, h, pkt, &sz);
        double ms = ft.elapsed_ms();

        if (ret == 0 && sz > 0) {
            encoded++;
            latencies.push_back(ms);
            pkt_sizes.push_back(sz);

            // 检测关键帧 (NAL type 5 = IDR)
            if (sz >= 5 && (pkt[4] & 0x1F) == 5) {
                keyframe_indices.push_back(i);
            }
        } else {
            errors++;
            if (errors <= 5) {
                printf("  Frame %d: encode error ret=%d size=%d\n", i, ret, sz);
            }
        }

        // 进度
        if ((i + 1) % 200 == 0) {
            printf("  Progress: %d/%d frames (%.1f%%)\n",
                   i + 1, total_frames, (i + 1) * 100.0 / total_frames);
        }
    }

    double total_elapsed = total_timer.elapsed_ms();

    // ================================================================
    // 统计报告
    // ================================================================
    TEST_SECTION("Stress test results");

    printf("\n  Encoded: %d/%d frames (%.1f%%)\n",
           encoded, total_frames, encoded * 100.0 / total_frames);
    printf("  Errors: %d\n", errors);
    printf("  Total time: %.0f ms\n", total_elapsed);
    printf("  Throughput: %.1f fps\n", encoded * 1000.0 / total_elapsed);
    printf("  Keyframes: %d (avg interval: %.1f frames)\n",
           (int)keyframe_indices.size(),
           keyframe_indices.size() > 1
               ? (double)(keyframe_indices.back() - keyframe_indices.front())
                 / (keyframe_indices.size() - 1)
               : 0);

    if (!latencies.empty()) {
        std::sort(latencies.begin(), latencies.end());
        double sum = std::accumulate(latencies.begin(), latencies.end(), 0.0);
        double avg = sum / latencies.size();
        double p50 = latencies[latencies.size() / 2];
        double p95 = latencies[latencies.size() * 95 / 100];
        double p99 = latencies[latencies.size() * 99 / 100];

        printf("\n  Latency (ms/frame):\n");
        printf("    avg=%.2f  min=%.2f  max=%.2f\n",
               avg, latencies.front(), latencies.back());
        printf("    p50=%.2f  p95=%.2f  p99=%.2f\n", p50, p95, p99);

        if (!pkt_sizes.empty()) {
            int min_sz = *std::min_element(pkt_sizes.begin(), pkt_sizes.end());
            int max_sz = *std::max_element(pkt_sizes.begin(), pkt_sizes.end());
            long long sum_sz = std::accumulate(pkt_sizes.begin(), pkt_sizes.end(), 0LL);
            double avg_sz = (double)sum_sz / pkt_sizes.size();
            double actual_bitrate = sum_sz * 8.0 * fps_target / (encoded * 1000.0);
            printf("  Packet size (bytes): avg=%.0f  min=%d  max=%d\n",
                   avg_sz, min_sz, max_sz);
            printf("  Effective bitrate: %.0f kbps (target: %d kbps)\n",
                   actual_bitrate, bitrate_kbps);
        }
    }

    // 断言
    TEST_ASSERT(encoded >= total_frames * 0.95, "At least 95% frames encoded");
    TEST_ASSERT(errors <= total_frames * 0.05, "Error rate < 5%");
    TEST_ASSERT(keyframe_indices.size() >= 2, "At least 2 keyframes generated");

    // ================================================================
    // 清理
    // ================================================================
    enc.release();
    TEST_ASSERT(!enc.isInitialized(), "Encoder released");

    TEST_REPORT();
}
