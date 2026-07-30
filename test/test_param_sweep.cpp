/**
 * @file test_param_sweep.cpp
 * @brief 超参数扫描测试 — 笛卡尔积遍历 + ALERT 触发率统计
 *
 * 以 1 路 MP4 作为输入，遍历超参数组合的笛卡尔积，
 * 记录每组的 ALERT 触发情况和生成的录像文件。
 *
 * 输出: param_sweep_log.csv (逗号分隔，UTF-8)
 *
 * 扫描参数:
 *   conf_threshold       — 置信度阈值
 *   proximity_area_ratio — 靠近面积占比阈值
 *   watch_frame_skip     — WATCH 跳帧数
 *   nms_threshold        — NMS 阈值
 *
 * 用法:
 *   ./test_param_sweep <mp4_file> [max_combinations]
 */

#include "pipeline/pipeline.h"
#include "config/app_config.h"
#include "capture/file_reader.h"
#include "utils/frame_buffer.h"
#include "utils/logger.h"
#include "test_common.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <string>
#include <fstream>
#include <chrono>
#include <thread>
#include <algorithm>
#include <sys/stat.h>

using namespace lpd;
using namespace lpd_test;

// ================================================================
// 扫描参数空间
// ================================================================
static const float CONF_THRESHOLDS[]       = {0.20f, 0.30f, 0.40f, 0.50f};
static const float PROXIMITY_RATIOS[]      = {0.05f, 0.08f, 0.12f, 0.15f, 0.20f};
static const int   WATCH_SKIPS[]           = {5, 10, 15};
static const float NMS_THRESHOLDS[]        = {0.30f, 0.45f, 0.60f};

struct ParamCombo {
    float conf_thresh;
    float proximity_ratio;
    int watch_skip;
    float nms_thresh;

    std::string toCsvHeader() const {
        return "conf_threshold,proximity_ratio,watch_skip,nms_threshold,"
               "alert_triggered,alert_count,video_count,video_files,run_duration_ms";
    }
    std::string toCsv() const;
};

// 存储在 sweep 结果行中
struct SweepResult {
    ParamCombo params;
    bool alert_triggered = false;
    int alert_count = 0;
    std::vector<std::string> video_files;
    double run_duration_ms = 0;
    int infer_result_count = 0;
    int track_frame_count = 0;
    int close_frame_count = 0;
    float max_area_ratio = 0.0f;
};

std::string ParamCombo::toCsv() const {
    // 占位 — 实际格式化在 SweepResult 中
    return "";
}

// ================================================================
// 生成笛卡尔积
// ================================================================
static std::vector<ParamCombo> generateCombinations() {
    std::vector<ParamCombo> combos;
    for (float ct : CONF_THRESHOLDS)
    for (float pr : PROXIMITY_RATIOS)
    for (int ws : WATCH_SKIPS)
    for (float nt : NMS_THRESHOLDS)
    {
        combos.push_back({ct, pr, ws, nt});
    }
    return combos;
}

// ================================================================
// 获取 MP4 文件时长 (通过 OpenCV)
// ================================================================
static double getVideoDuration(const std::string& path) {
    cv::VideoCapture cap(path);
    if (!cap.isOpened()) return 15.0;  // default
    double fps = cap.get(cv::CAP_PROP_FPS);
    double frames = cap.get(cv::CAP_PROP_FRAME_COUNT);
    cap.release();
    if (fps <= 0) return 15.0;
    return frames / fps;
}

// ================================================================
// 运行单次 sweep
// ================================================================
static SweepResult runSweep(const ParamCombo& params, const std::string& mp4_path,
                            double run_duration_sec) {
    SweepResult result;
    result.params = params;

    // 配置 AppConfig 单例
    auto& cfg = AppConfig::getInstance();

    // 保留基础配置不变，只改扫描参数
    cfg.conf_threshold = params.conf_thresh;
    cfg.proximity_area_ratio = params.proximity_ratio;
    cfg.watch_frame_skip = params.watch_skip;
    cfg.nms_threshold = params.nms_thresh;

    // 确保只有 1 路 file 模式
    cfg.cameras.clear();
    AppConfig::CameraConfig cam;
    cam.mode = CaptureMode::FILE_MP4;
    cam.url = mp4_path;
    cam.fps = 25;
    cfg.cameras.push_back(cam);

    cfg.enable_rtmp = false;  // 不需要推流
    cfg.output_dir = "clips";

    // 创建并运行 Pipeline
    Pipeline pipeline;
    if (!pipeline.initialize(cfg)) {
        fprintf(stderr, "  [SWEEP] Pipeline init failed for combo\n");
        result.run_duration_ms = 0;
        return result;
    }

    pipeline.start();
    LOG_INFO("[SWEEP] Running: conf=%.2f proximity=%.2f skip=%d nms=%.2f",
             params.conf_thresh, params.proximity_ratio,
             params.watch_skip, params.nms_thresh);

    // 等待视频循环一次 + 少量缓冲
    int wait_ms = static_cast<int>(run_duration_sec * 1000) + 3000;
    Timer timer;
    auto end_time = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(wait_ms);

    while (std::chrono::steady_clock::now() < end_time) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // 收集结果
    result.run_duration_ms = timer.elapsed_ms();
    result.alert_count = pipeline.getAlertCount();
    result.alert_triggered = (result.alert_count > 0);
    result.infer_result_count = pipeline.getInferResultCount();
    result.track_frame_count = pipeline.getTrackFrameCount();
    result.close_frame_count = pipeline.getCloseFrameCount();
    result.max_area_ratio = pipeline.getMaxAreaRatio();

    // 停止管道。若仍在 ALERT，Pipeline::stop() 会收尾录像并记录文件路径。
    pipeline.stop();

    // 收集视频文件列表
    for (const auto& f : pipeline.getAlertFiles()) {
        result.video_files.push_back(f);
    }

    LOG_INFO("[SWEEP] Result: alert=%d count=%d videos=%zu time=%.0fms",
             result.alert_triggered ? 1 : 0, result.alert_count,
             result.video_files.size(), result.run_duration_ms);

    return result;
}

// ================================================================
// 输出结果 CSV
// ================================================================
static void writeCsv(const std::string& path, const std::vector<SweepResult>& results) {
    std::ofstream ofs(path);
    if (!ofs.is_open()) {
        fprintf(stderr, "Cannot write: %s\n", path.c_str());
        return;
    }

    // Header
    ofs << "conf_threshold,proximity_ratio,watch_skip,nms_threshold,"
        << "alert_triggered,alert_count,video_count,video_files,run_duration_ms,"
        << "infer_result_count,track_frame_count,close_frame_count,max_area_ratio\n";

    int triggered = 0;
    for (const auto& r : results) {
        ofs << r.params.conf_thresh << ","
            << r.params.proximity_ratio << ","
            << r.params.watch_skip << ","
            << r.params.nms_thresh << ","
            << (r.alert_triggered ? "YES" : "NO") << ","
            << r.alert_count << ","
            << r.video_files.size() << ",";

        // 视频文件列表 (分号分隔)
        if (r.video_files.empty()) {
            ofs << "\"\"";
        } else {
            ofs << "\"";
            for (size_t i = 0; i < r.video_files.size(); i++) {
                if (i > 0) ofs << ";";
                ofs << r.video_files[i];
            }
            ofs << "\"";
        }

        ofs << "," << static_cast<int>(r.run_duration_ms)
            << "," << r.infer_result_count
            << "," << r.track_frame_count
            << "," << r.close_frame_count
            << "," << r.max_area_ratio << "\n";

        if (r.alert_triggered) triggered++;
    }

    ofs.close();
    printf("\n  CSV written: %s\n", path.c_str());
    printf("  Summary: %d/%zu combinations triggered ALERT (%.1f%%)\n",
           triggered, results.size(), triggered * 100.0 / results.size());
}

// ================================================================
// 打印摘要表
// ================================================================
static void printSummary(const std::vector<SweepResult>& results) {
    printf("\n============================================================\n");
    printf("  Parameter Sweep Summary\n");
    printf("============================================================\n");

    // 按 conf_threshold 分组统计
    printf("\n  Alert rate by conf_threshold:\n");
    for (float ct : CONF_THRESHOLDS) {
        int total = 0, hit = 0;
        for (const auto& r : results) {
            if (r.params.conf_thresh == ct) { total++; if (r.alert_triggered) hit++; }
        }
        printf("    conf=%.2f: %d/%d (%.0f%%)\n", ct, hit, total,
               total > 0 ? hit * 100.0 / total : 0);
    }

    // 按 proximity_ratio 分组统计
    printf("\n  Alert rate by proximity_ratio:\n");
    for (float pr : PROXIMITY_RATIOS) {
        int total = 0, hit = 0;
        for (const auto& r : results) {
            if (r.params.proximity_ratio == pr) { total++; if (r.alert_triggered) hit++; }
        }
        printf("    proximity=%.2f: %d/%d (%.0f%%)\n", pr, hit, total,
               total > 0 ? hit * 100.0 / total : 0);
    }

    // 按 watch_skip 分组统计
    printf("\n  Alert rate by watch_skip:\n");
    for (int ws : WATCH_SKIPS) {
        int total = 0, hit = 0;
        for (const auto& r : results) {
            if (r.params.watch_skip == ws) { total++; if (r.alert_triggered) hit++; }
        }
        printf("    skip=%d: %d/%d (%.0f%%)\n", ws, hit, total,
               total > 0 ? hit * 100.0 / total : 0);
    }

    // Top-5 最容易触发 ALERT 的组合
    printf("\n  Top-5 easiest to trigger:\n");
    std::vector<const SweepResult*> sorted;
    for (const auto& r : results) sorted.push_back(&r);
    std::sort(sorted.begin(), sorted.end(), [](const SweepResult* a, const SweepResult* b) {
        if (a->alert_triggered != b->alert_triggered) return a->alert_triggered > b->alert_triggered;
        return a->alert_count > b->alert_count;
    });
    for (int i = 0; i < 5 && i < (int)sorted.size(); i++) {
        const auto& r = *sorted[i];
        printf("    conf=%.2f proximity=%.2f skip=%d nms=%.2f | alert=%s count=%d\n",
               r.params.conf_thresh, r.params.proximity_ratio,
               r.params.watch_skip, r.params.nms_thresh,
               r.alert_triggered ? "YES" : "NO", r.alert_count);
    }
    printf("============================================================\n");
}

// ================================================================
// main
// ================================================================
int main(int argc, char* argv[]) {
    printf("=== Hyperparameter Sweep Test ===\n");

    if (argc < 2) {
        fprintf(stderr, "Usage: %s <mp4_file> [max_combinations]\n", argv[0]);
        fprintf(stderr, "  Sweeps %zu parameter combos over:\n",
                (sizeof(CONF_THRESHOLDS) / sizeof(CONF_THRESHOLDS[0])) *
                (sizeof(PROXIMITY_RATIOS) / sizeof(PROXIMITY_RATIOS[0])) *
                (sizeof(WATCH_SKIPS) / sizeof(WATCH_SKIPS[0])) *
                (sizeof(NMS_THRESHOLDS) / sizeof(NMS_THRESHOLDS[0])));
        fprintf(stderr, "  conf_threshold:       [");
        for (float v : CONF_THRESHOLDS) fprintf(stderr, "%.2f ", v);
        fprintf(stderr, "]\n  proximity_area_ratio: [");
        for (float v : PROXIMITY_RATIOS) fprintf(stderr, "%.2f ", v);
        fprintf(stderr, "]\n  watch_frame_skip:     [");
        for (int v : WATCH_SKIPS) fprintf(stderr, "%d ", v);
        fprintf(stderr, "]\n  nms_threshold:        [");
        for (float v : NMS_THRESHOLDS) fprintf(stderr, "%.2f ", v);
        fprintf(stderr, "]\n");
        return 1;
    }

    std::string mp4_path = argv[1];
    int max_combos = (argc >= 3) ? std::atoi(argv[2]) : -1;

    // 生成参数组合
    std::vector<ParamCombo> combos = generateCombinations();
    if (max_combos > 0 && max_combos < (int)combos.size()) {
        combos.resize(max_combos);
    }

    double video_duration = getVideoDuration(mp4_path);
    printf("Video: %s (%.1f sec)\n", mp4_path.c_str(), video_duration);
    printf("Combinations: %zu\n", combos.size());
    printf("Estimated time: %.0f min\n",
           combos.size() * (video_duration + 5) / 60.0);
    printf("\n");

    // 确认开始
    printf("Press Enter to start sweep (or Ctrl+C to cancel)...\n");
    getchar();

    // 运行扫描
    std::vector<SweepResult> results;
    results.reserve(combos.size());

    Timer total_timer;
    for (size_t i = 0; i < combos.size(); i++) {
        printf("\n[%zu/%zu] conf=%.2f proximity=%.2f skip=%d nms=%.2f ...\n",
               i + 1, combos.size(),
               combos[i].conf_thresh, combos[i].proximity_ratio,
               combos[i].watch_skip, combos[i].nms_thresh);

        auto result = runSweep(combos[i], mp4_path, video_duration);
        results.push_back(result);

        printf("  → alert=%s count=%d videos=%zu time=%.0fms [elapsed=%.0fs]\n",
               result.alert_triggered ? "YES" : "NO",
               result.alert_count, result.video_files.size(),
               result.run_duration_ms,
               total_timer.elapsed_ms() / 1000.0);

        // 每 10 个组合保存一次中间结果
        if ((i + 1) % 10 == 0) {
            writeCsv("param_sweep_log_partial.csv", results);
        }
    }

    double total_elapsed = total_timer.elapsed_ms() / 1000.0;
    printf("\nTotal sweep time: %.0f sec (%.1f min)\n",
           total_elapsed, total_elapsed / 60.0);

    // 输出最终结果
    writeCsv("param_sweep_log.csv", results);
    printSummary(results);

    TEST_REPORT();
}
