/**
 * @file app_config.h
 * @brief 全局配置单例
 *
 * 支持从 .config 文件加载 key=value 格式的配置项。
 * C++11 Magic Static 保证线程安全初始化。
 *
 * 采集模式:
 *   CAMERA  - RTSP/RTMP/V4L2 实时摄像头 (StreamLoader)
 *   FILE_MP4 - 本地 MP4 视频文件 (FileReader)
 */

#ifndef LOW_POWER_APP_CONFIG_H
#define LOW_POWER_APP_CONFIG_H

#include <string>
#include <vector>
#include <cstdint>

namespace lpd {

/// 采集源类型
enum class CaptureMode {
    CAMERA,   // RTSP/RTMP/V4L2 实时摄像头
    FILE_MP4  // 本地 MP4 视频文件
};

class AppConfig {
public:
    // ================================================================
    // 摄像头配置 (支持 camera 模式和 file 模式)
    // ================================================================
    struct CameraConfig {
        std::string name;                         // 标识名 (camera0, camera1, ...)
        CaptureMode mode = CaptureMode::CAMERA;  // 采集模式
        std::string url;                          // CAMERA: RTSP/RTMP 或 /dev/video0
                                                  // FILE:   MP4 文件路径
        int width = 1920;
        int height = 1080;
        int fps = 25;
        std::string codec = "h264";               // CAMERA 模式用: h264 / h265
    };

    // ================================================================
    // 获取全局单例
    // ================================================================
    static AppConfig& getInstance();

    // ================================================================
    // 加载配置
    // ================================================================
    bool load(const std::string& config_path);

    // 若 config_path 为空，按以下顺序查找:
    //   1. 环境变量 LPD_CONFIG
    //   2. ./default.config
    //   3. 返回 false
    bool loadFromDefault();

    // 打印当前所有配置 (DEBUG 用)
    void print() const;

    // 工具函数
    static CaptureMode parseCaptureMode(const std::string& s);
    static const char* captureModeStr(CaptureMode m);

    // ================================================================
    // 摄像机
    // ================================================================
    std::vector<CameraConfig> cameras;
    int cameraCount() const { return static_cast<int>(cameras.size()); }

    // ================================================================
    // 模型
    // ================================================================
    std::string model_path = "models/person_detect.rknn";
    int img_size = 640;
    float conf_threshold = 0.4f;
    float nms_threshold = 0.45f;

    // ================================================================
    // 双模式策略
    // ================================================================
    int watch_frame_skip = 10;
    int alert_frame_skip = 1;
    float proximity_area_ratio = 0.12f;
    int alert_hold_time_ms = 2000;  // ALERT→WATCH: 无人靠近持续此时间后退出 (ms)

    // ================================================================
    // 录像
    // ================================================================
    std::string output_dir = "clips";
    int output_fps = 25;
    int output_width = 1280;
    int output_height = 1080;

    // ================================================================
    // 推流
    // ================================================================
    std::string rtmp_url = "rtmp://127.0.0.1/live/stream";
    std::string rtsp_url = "";
    int stream_bitrate = 2000000;
    bool enable_rtmp = true;
    bool enable_rtsp = false;

    // ================================================================
    // 行为分析
    // ================================================================
    float behavior_approach_speed_thresh = 0.002f;

    // ================================================================
    // 系统
    // ================================================================
    int npu_core_mask = 0;      // 0=auto, 1=core0, 2=core1, 3=core2
    bool headless = true;
    int frame_buffer_size = 4;  // 每路缓冲帧数

public:
    AppConfig() = default;
    ~AppConfig() = default;
    AppConfig(const AppConfig&) = default;
    AppConfig& operator=(const AppConfig&) = default;

private:

    void parseLine(const std::string& line);
    void setValue(const std::string& key, const std::string& value);
    void applyDefaults();

    bool loadFromFile(const std::string& path);

    std::string trim(const std::string& s);
    bool parseBool(const std::string& s, bool default_val = false);
};

} // namespace lpd

#endif // LOW_POWER_APP_CONFIG_H
