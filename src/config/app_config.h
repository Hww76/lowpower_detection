/**
 * @file app_config.h
 * @brief 全局配置单例
 *
 * 支持从 .config 文件加载 key=value 格式的配置项。
 * C++11 Magic Static 保证线程安全初始化。
 *
 * 采集模式:
 *   CAMERA   - RTSP/RTMP/H264/H265 编码流 (StreamLoader)
 *   FILE_MP4 - 本地 MP4 视频文件 (FileReader)
 *   V4L2_MIPI - MIPI 摄像头 V4L2 raw 帧 (LocalCameraReader)
 *   V4L2_USB  - USB 摄像头 V4L2 raw 帧 (LocalCameraReader)
 */

#ifndef LOW_POWER_APP_CONFIG_H
#define LOW_POWER_APP_CONFIG_H

#include <string>
#include <vector>
#include <cstdint>

namespace lpd {

/// 采集源类型
enum class CaptureMode {
    CAMERA,    // RTSP/RTMP/H264/H265 编码流 (StreamLoader)
    FILE_MP4,  // 本地 MP4 视频文件
    MIPI_CAMERA, // MIPI 摄像头 V4L2 raw 帧
    USB_CAMERA   // USB 摄像头 V4L2 raw 帧
};

/// 编码队列满时的丢帧策略
enum class FrameDropPolicy {
    DROP_OLDEST,   // 丢弃队列中最旧的帧（保留最新画面）
    DROP_NEWEST,   // 丢弃当前新帧（保留已入队旧帧）
};

class AppConfig {
public:
    // ================================================================
    // 摄像头配置 (支持 camera 模式和 file 模式)
    // ================================================================
    struct CameraConfig {
        std::string name;                         // 标识名 (camera0, camera1, ...)
        CaptureMode mode = CaptureMode::CAMERA;  // 采集模式
        std::string url;                          // CAMERA: RTSP/RTMP 编码流
                                                  // FILE:   MP4 文件路径
                                                  // V4L2:   /dev/videoX 设备节点
        int width = 0;
        int height = 0;
        int fps = 25;
        std::string codec = "h264";               // CAMERA 模式用: h264 / h265

        // V4L2 MIPI/USB 摄像头配置
        std::string pixel_format = "nv12";        // nv12 / yuyv / bgr24
        int buffer_count = 4;                      // V4L2 MMAP 缓冲区数量
        bool set_format = true;                    // 是否主动 VIDIOC_S_FMT
        bool mirror = false;                       // 是否镜像
        int rotation = 0;                          // 0 / 90 / 180 / 270
        bool mipi_fallback = false;                // MIPI 节点失败后尝试候选节点
        std::vector<std::string> fallback_nodes;   // MIPI 候选 /dev/videoX 列表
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
    //   2. ./config/default.config
    //   3. ./default.config
    //   4. 返回 false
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
    // 跟踪器参数 (跳帧越大，max_age/min_hits 应越小)
    // ================================================================
    int tracker_max_age = 5;          // 最大丢失帧数后删除 track (跳帧时按推理帧算)
    int tracker_min_hits = 2;         // 最小连续命中数确认 track

    // ================================================================
    // 录像
    // ================================================================
    std::string output_dir = "clips";
    int output_fps = 25;
    int output_width = 1280;
    int output_height = 1080;
    FrameDropPolicy recorder_frame_drop = FrameDropPolicy::DROP_OLDEST;  // 编码队列满时丢帧策略

    // ================================================================
    // 推流
    // ================================================================
    std::string rtmp_url = "rtmp://127.0.0.1/live/stream";
    std::string rtsp_url = "";
    int stream_bitrate = 2000000;
    bool enable_rtmp = true;
    bool enable_rtsp = false;

    // ================================================================
    // TCP 文件传输服务
    // ================================================================
    bool enable_file_sender = false;        // 是否启用 TCP 文件传输
    int file_sender_port = 19100;           // 监听端口

    // ================================================================
    // 行为分析
    // ================================================================
    float behavior_approach_speed_thresh = 0.002f;

    // ================================================================
    // 六轴传感器 (陀螺仪晃动检测)
    // ================================================================
    bool gyro_enabled = false;              // 是否启用陀螺仪晃动检测
    float gyro_shake_threshold = 15.0f;     // 晃动角速度阈值 (°/s)
    int gyro_shake_confirm_ms = 200;        // 晃动确认时间 (ms)
    int gyro_shake_quiet_ms = 2000;         // 晃动停止确认时间 (ms)
    std::string gyro_device;               // 手动指定 input 设备 (空=自动扫描)
    std::string gyro_misc_device = "/dev/gyrosensor";           // misc 控制设备
    std::string gyro_calib_sysfs = "/sys/class/sensor_class/gyro_calibration";  // 校准节点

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
