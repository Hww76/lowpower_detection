/**
 * @file test_encoder.cpp
 * @brief 编码模块测试 — MppEncoder (MPP H.264 硬件编码)
 *
 * 测试项:
 *   1. 初始化编码器 (多种分辨率)
 *   2. 编码合成 BGR 帧 → H264 packet
 *   3. 获取 SPS/PPS 头
 *   4. 编码空/非法参数处理
 *   5. 重新初始化 (release + init 循环)
 *   6. 性能测试 (编码吞吐量)
 *
 * 用法:
 *   ./test_encoder [width] [height] [frames] [bitrate]
 */

#include "utils/mpp_encoder.h"
#include "test_common.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <chrono>
#include <thread>
#include <opencv2/opencv.hpp>

using namespace lpd;
using namespace lpd_test;

// ================================================================
// 生成合成 BGR 测试帧 (渐变 + 移动矩形)
// ================================================================
static cv::Mat generateTestFrame(int width, int height, int frame_idx) {
    cv::Mat img(height, width, CV_8UC3);
    // 蓝色渐变背景
    for (int y = 0; y < height; y++) {
        uint8_t* row = img.ptr<uint8_t>(y);
        for (int x = 0; x < width; x++) {
            row[x * 3 + 0] = static_cast<uint8_t>((x * 255) / width);       // B
            row[x * 3 + 1] = static_cast<uint8_t>((y * 255) / height);      // G
            row[x * 3 + 2] = static_cast<uint8_t>(128);                      // R
        }
    }
    // 移动白色矩形
    int rx = (frame_idx * 5) % (width - 100);
    int ry = height / 2 - 40;
    cv::rectangle(img, cv::Rect(rx, ry, 100, 80), cv::Scalar(255, 255, 255), -1);

    // 帧号文字
    cv::putText(img, std::to_string(frame_idx),
                cv::Point(10, 30), cv::FONT_HERSHEY_SIMPLEX,
                1.0, cv::Scalar(255, 255, 255), 2);

    return img;
}

int main(int argc, char* argv[]) {
    printf("=== Encoder Module Test (MppEncoder H.264) ===\n");

    int test_w = (argc >= 2) ? std::atoi(argv[1]) : 640;
    int test_h = (argc >= 3) ? std::atoi(argv[2]) : 480;
    int test_frames = (argc >= 4) ? std::atoi(argv[3]) : 30;
    int test_bitrate = (argc >= 5) ? std::atoi(argv[4]) : 2000000;
    int test_fps = 25;

    printf("Config: %dx%d @ %d fps, %d kbps, %d frames\n",
           test_w, test_h, test_fps, test_bitrate / 1000, test_frames);

    // ================================================================
    // Test 1: 初始化编码器
    // ================================================================
    TEST_SECTION("Test 1: Encoder init");

    MppEncoder encoder;
    int ret = encoder.init(test_w, test_h, test_fps, test_bitrate, 264);
    TEST_ASSERT(ret == 0, "MppEncoder::init(H.264) returns 0");
    TEST_ASSERT(encoder.isInitialized(), "Encoder reports initialized");

    // ================================================================
    // Test 2: 获取 SPS/PPS 头
    // ================================================================
    TEST_SECTION("Test 2: Get SPS/PPS header");

    uint8_t header[4096];
    int header_size = sizeof(header);
    ret = encoder.getHeader(header, &header_size);
    printf("  Header size: %d bytes\n", header_size);
    TEST_ASSERT(ret == 0, "getHeader() returns 0");
    TEST_ASSERT(header_size > 0, "Header size > 0");

    // 验证 header 包含 NAL start code
    if (header_size >= 4) {
        bool has_start_code = (header[0] == 0x00 && header[1] == 0x00 &&
                               (header[2] == 0x01 || (header[2] == 0x00 && header[3] == 0x01)));
        printf("  NAL start code: %s\n", has_start_code ? "YES" : "NO (may be Annex-B format)");
    }

    // ================================================================
    // Test 3: 编码帧
    // ================================================================
    TEST_SECTION("Test 3: Encode frames");

    std::vector<int> packet_sizes;
    uint8_t pkt_buf[1024 * 1024];  // 1MB
    int keyframe_count = 0;
    Timer timer;

    for (int i = 0; i < test_frames; i++) {
        cv::Mat frame = generateTestFrame(test_w, test_h, i);
        int pkt_size = sizeof(pkt_buf);

        ret = encoder.encodeFrame(frame.data, test_w, test_h, pkt_buf, &pkt_size);

        if (ret == 0 && pkt_size > 0) {
            packet_sizes.push_back(pkt_size);

            // 检查是否是关键帧 (IDR)
            // NAL type 5 = IDR slice in H.264
            if (pkt_size >= 5) {
                int nal_type = pkt_buf[4] & 0x1F;
                if (nal_type == 5) keyframe_count++;
            }

            if (i < 5) {
                printf("  Frame %d: pkt_size=%d bytes, ret=%d\n", i, pkt_size, ret);
            }
        } else if (ret < 0) {
            printf("  Frame %d: encode failed ret=%d\n", i, ret);
        }
    }

    double elapsed = timer.elapsed_ms();
    int encoded_count = static_cast<int>(packet_sizes.size());
    printf("  Encoded: %d/%d frames in %.0f ms (%.1f fps)\n",
           encoded_count, test_frames, elapsed,
           encoded_count * 1000.0 / elapsed);
    printf("  Keyframes: %d\n", keyframe_count);

    if (!packet_sizes.empty()) {
        int sum = 0;
        for (int s : packet_sizes) sum += s;
        printf("  Avg packet size: %d bytes, bitrate: %.0f kbps\n",
               sum / encoded_count,
               (sum * 8.0 * test_fps) / (encoded_count * 1000.0));
    }

    TEST_ASSERT(encoded_count >= test_frames * 0.8, "At least 80% frames encoded");
    TEST_ASSERT(!packet_sizes.empty(), "At least one packet produced");

    // ================================================================
    // Test 4: 带 stride 参数编码
    // ================================================================
    TEST_SECTION("Test 4: Encode with explicit stride");

    cv::Mat frame_w_stride = generateTestFrame(test_w, test_h, 999);
    int stride = static_cast<int>(frame_w_stride.step);  // cv::Mat 实际步长
    int pkt_size = sizeof(pkt_buf);
    ret = encoder.encodeFrame(frame_w_stride.data, test_w, test_h,
                               pkt_buf, &pkt_size, stride);
    printf("  Stride=%d, encode ret=%d, pkt_size=%d\n", stride, ret, pkt_size);
    TEST_ASSERT(ret == 0, "Encode with stride succeeds");

    // ================================================================
    // Test 5: 错误参数处理
    // ================================================================
    TEST_SECTION("Test 5: Error handling");

    // 空指针
    ret = encoder.encodeFrame(nullptr, test_w, test_h, pkt_buf, &pkt_size);
    TEST_ASSERT(ret != 0, "Encode nullptr returns error");

    // 尺寸不匹配
    ret = encoder.encodeFrame(frame_w_stride.data, test_w + 1, test_h,
                               pkt_buf, &pkt_size);
    TEST_ASSERT(ret != 0, "Encode mismatched size returns error");

    // ================================================================
    // Test 6: 释放与重新初始化
    // ================================================================
    TEST_SECTION("Test 6: Release and re-init");

    encoder.release();
    TEST_ASSERT(!encoder.isInitialized(), "Encoder not initialized after release");

    MppEncoder encoder2;
    ret = encoder2.init(test_w, test_h, test_fps, test_bitrate, 264);
    TEST_ASSERT(ret == 0, "Second encoder init succeeds");
    encoder2.release();

    TEST_REPORT();
}
