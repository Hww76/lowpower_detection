/**
 * @file app_config.cpp
 * @brief AppConfig 单例实现
 */

#include "config/app_config.h"
#include "utils/logger.h"

#include <fstream>
#include <cstdlib>
#include <cstring>
#include <algorithm>

namespace lpd {

// ---- 辅助 ----

std::string AppConfig::trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

bool AppConfig::parseBool(const std::string& s, bool default_val) {
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    if (lower == "true" || lower == "yes" || lower == "1" || lower == "on")
        return true;
    if (lower == "false" || lower == "no" || lower == "0" || lower == "off")
        return false;
    return default_val;
}

namespace {
std::vector<std::string> splitList(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t comma = s.find(',', start);
        std::string item = (comma == std::string::npos)
            ? s.substr(start)
            : s.substr(start, comma - start);
        size_t first = item.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            size_t last = item.find_last_not_of(" \t\r\n");
            out.push_back(item.substr(first, last - first + 1));
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}
}

CaptureMode AppConfig::parseCaptureMode(const std::string& s) {
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    if (lower == "file" || lower == "mp4" || lower == "file_mp4")
        return CaptureMode::FILE_MP4;
    if (lower == "mipi" || lower == "v4l2_mipi")
        return CaptureMode::MIPI_CAMERA;
    if (lower == "usb" || lower == "v4l2_usb")
        return CaptureMode::USB_CAMERA;
    return CaptureMode::CAMERA;  // 兼容 camera / stream / rtsp 及旧配置
}

const char* AppConfig::captureModeStr(CaptureMode m) {
    switch (m) {
        case CaptureMode::CAMERA:      return "camera";
        case CaptureMode::FILE_MP4:    return "file";
        case CaptureMode::MIPI_CAMERA: return "mipi";
        case CaptureMode::USB_CAMERA:  return "usb";
    }
    return "unknown";
}

// ---- 单例 ----

AppConfig& AppConfig::getInstance() {
    static AppConfig instance;
    return instance;
}

// ---- 解析 ----

void AppConfig::parseLine(const std::string& line) {
    std::string trimmed = trim(line);
    if (trimmed.empty() || trimmed[0] == '#') return;

    size_t eq = trimmed.find('=');
    if (eq == std::string::npos) return;

    std::string key = trim(trimmed.substr(0, eq));
    std::string value = trim(trimmed.substr(eq + 1));

    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value = value.substr(1, value.size() - 2);
    } else {
        size_t hash = value.find('#');
        if (hash != std::string::npos) {
            value = trim(value.substr(0, hash));
        }
    }
    setValue(key, value);
}

void AppConfig::setValue(const std::string& key, const std::string& value) {
    if (key.empty()) return;

    // ---- 摄像头 (camera0_mode, camera0_url, ...) ----
    if (key.compare(0, 6, "camera") == 0) {
        size_t end = key.find('_', 6);
        if (end == std::string::npos) return;

        int idx = std::atoi(key.substr(6, end - 6).c_str());
        std::string field = key.substr(end + 1);

        while ((int)cameras.size() <= idx) {
            CameraConfig cam;
            cam.name = "camera" + std::to_string(cameras.size());
            cameras.push_back(cam);
        }

        auto& cam = cameras[idx];
        if (field == "mode")            cam.mode = parseCaptureMode(value);
        else if (field == "url")        cam.url = value;
        else if (field == "width")      cam.width = std::atoi(value.c_str());
        else if (field == "height")     cam.height = std::atoi(value.c_str());
        else if (field == "fps")        cam.fps = std::atoi(value.c_str());
        else if (field == "codec")      cam.codec = value;
        else if (field == "pixel_format") cam.pixel_format = value;
        else if (field == "buffer_count") cam.buffer_count = std::atoi(value.c_str());
        else if (field == "set_format") cam.set_format = parseBool(value, true);
        else if (field == "mirror")     cam.mirror = parseBool(value, false);
        else if (field == "rotation")   cam.rotation = std::atoi(value.c_str());
        else if (field == "mipi_fallback") cam.mipi_fallback = parseBool(value, false);
        else if (field == "fallback_nodes") cam.fallback_nodes = splitList(value);
        return;
    }

    // ---- 模型 ----
    if (key == "model_path")                 model_path = value;
    else if (key == "img_size")             img_size = std::atoi(value.c_str());
    else if (key == "conf_threshold")       conf_threshold = std::atof(value.c_str());
    else if (key == "nms_threshold")        nms_threshold = std::atof(value.c_str());
    // ---- 策略 ----
    else if (key == "watch_frame_skip")     watch_frame_skip = std::atoi(value.c_str());
    else if (key == "alert_frame_skip")     alert_frame_skip = std::atoi(value.c_str());
    else if (key == "proximity_area_ratio") proximity_area_ratio = std::atof(value.c_str());
    else if (key == "alert_hold_time_ms")   alert_hold_time_ms = std::atoi(value.c_str());
    // ---- 跟踪器 ----
    else if (key == "tracker_max_age")       tracker_max_age = std::atoi(value.c_str());
    else if (key == "tracker_min_hits")      tracker_min_hits = std::atoi(value.c_str());
    // ---- 录像 ----
    else if (key == "output_dir")           output_dir = value;
    else if (key == "output_fps")           output_fps = std::atoi(value.c_str());
    else if (key == "output_width")         output_width = std::atoi(value.c_str());
    else if (key == "output_height")        output_height = std::atoi(value.c_str());
    else if (key == "recorder_frame_drop") {
        std::string lower = value;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
        if (lower == "drop_newest") recorder_frame_drop = FrameDropPolicy::DROP_NEWEST;
        else                        recorder_frame_drop = FrameDropPolicy::DROP_OLDEST;
    }
    // ---- 推流 ----
    else if (key == "rtmp_url")             rtmp_url = value;
    else if (key == "rtsp_url")             rtsp_url = value;
    else if (key == "stream_bitrate")       stream_bitrate = std::atoi(value.c_str());
    else if (key == "enable_rtmp")          enable_rtmp = parseBool(value, true);
    else if (key == "enable_rtsp")          enable_rtsp = parseBool(value, false);
    // ---- 文件传输服务 ----
    else if (key == "enable_file_sender")   enable_file_sender = parseBool(value, false);
    else if (key == "file_sender_port")     file_sender_port = std::atoi(value.c_str());
    // ---- 行为 ----
    else if (key == "behavior_approach_speed_thresh") behavior_approach_speed_thresh = std::atof(value.c_str());
    // ---- 六轴传感器 ----
    else if (key == "gyro_enabled")            gyro_enabled = parseBool(value, false);
    else if (key == "gyro_shake_threshold")    gyro_shake_threshold = std::atof(value.c_str());
    else if (key == "gyro_shake_confirm_ms")   gyro_shake_confirm_ms = std::atoi(value.c_str());
    else if (key == "gyro_shake_quiet_ms")     gyro_shake_quiet_ms = std::atoi(value.c_str());
    else if (key == "gyro_device")             gyro_device = value;
    else if (key == "gyro_misc_device")        gyro_misc_device = value;
    else if (key == "gyro_calib_sysfs")        gyro_calib_sysfs = value;
    // ---- 系统 ----
    else if (key == "npu_core_mask")        npu_core_mask = std::atoi(value.c_str());
    else if (key == "headless")             headless = parseBool(value, true);
    else if (key == "frame_buffer_size")    frame_buffer_size = std::atoi(value.c_str());
}

// ---- 加载 ----

bool AppConfig::loadFromFile(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        LOG_ERROR("无法打开配置文件: %s", path.c_str());
        return false;
    }

    std::string line;
    int line_no = 0;
    while (std::getline(file, line)) {
        line_no++;
        try {
            parseLine(line);
        } catch (...) {
            LOG_WARN("配置文件 %s 第 %d 行解析异常", path.c_str(), line_no);
        }
    }
    file.close();
    applyDefaults();
    return true;
}

bool AppConfig::load(const std::string& config_path) {
    if (!config_path.empty()) {
        return loadFromFile(config_path);
    }
    return loadFromDefault();
}

bool AppConfig::loadFromDefault() {
    const char* env_path = std::getenv("LPD_CONFIG");
    if (env_path && std::strlen(env_path) > 0) {
        LOG_INFO("使用环境变量 LPD_CONFIG: %s", env_path);
        return loadFromFile(env_path);
    }
    if (loadFromFile("config/default.config")) return true;
    if (loadFromFile("default.config")) return true;

    LOG_ERROR("未找到配置文件。请设置 LPD_CONFIG 或放置 config/default.config");
    return false;
}

void AppConfig::applyDefaults() {
    if (cameras.empty()) {
        CameraConfig cam;
        cam.name = "camera0";
        cam.url = "/dev/video0";
        cam.mode = CaptureMode::CAMERA;
        cameras.push_back(cam);
    }

    for (auto& cam : cameras) {
        if (cam.mode == CaptureMode::MIPI_CAMERA) {
            if (cam.url.empty()) cam.url = "/dev/video44";
            if (cam.width <= 0) cam.width = 3840;
            if (cam.height <= 0) cam.height = 2160;
            if (cam.pixel_format.empty()) cam.pixel_format = "nv12";
            if (cam.fallback_nodes.empty()) {
                cam.fallback_nodes = {"/dev/video44", "/dev/video53", "/dev/video62", "/dev/video71"};
            }
            cam.mipi_fallback = true;
        } else if (cam.mode == CaptureMode::USB_CAMERA) {
            if (cam.url.empty()) cam.url = "/dev/video81";
            if (cam.width <= 0) cam.width = 640;
            if (cam.height <= 0) cam.height = 480;
            if (cam.pixel_format.empty() || cam.pixel_format == "nv12") cam.pixel_format = "yuyv";
            cam.mipi_fallback = false;
        } else {
            if (cam.width <= 0) cam.width = 1920;
            if (cam.height <= 0) cam.height = 1080;
            if (cam.pixel_format.empty()) cam.pixel_format = "nv12";
        }
        if (cam.fps <= 0)     cam.fps = 25;
        if (cam.codec.empty()) cam.codec = "h264";
        if (cam.buffer_count < 2) cam.buffer_count = 4;
    }
    if (output_width <= 0)   output_width = 1280;
    if (output_height <= 0)  output_height = 720;
    if (output_fps <= 0)     output_fps = 25;
    if (frame_buffer_size <= 0) frame_buffer_size = 4;
}

void AppConfig::print() const {
    LOG_INFO("============================================");
    LOG_INFO("  Low Power Detection - Configuration");
    LOG_INFO("============================================");
    LOG_INFO("Cameras (%zu):", cameras.size());
    for (size_t i = 0; i < cameras.size(); ++i) {
        const auto& c = cameras[i];
        LOG_INFO("  [%zu] %s: mode=%s, url=%s, %dx%d@%dfps [%s] v4l2=%s buffers=%d set_format=%s mirror=%s rotation=%d fallback=%s",
                 i, c.name.c_str(), captureModeStr(c.mode),
                 c.url.c_str(), c.width, c.height, c.fps, c.codec.c_str(),
                 c.pixel_format.c_str(), c.buffer_count,
                 c.set_format ? "true" : "false",
                 c.mirror ? "true" : "false",
                 c.rotation,
                 c.mipi_fallback ? "true" : "false");
    }
    LOG_INFO("Model: %s (size=%d, conf=%.2f, nms=%.2f)",
             model_path.c_str(), img_size, conf_threshold, nms_threshold);
    LOG_INFO("Watch: skip=%d | Alert: skip=%d, hold_time=%dms",
             watch_frame_skip, alert_frame_skip, alert_hold_time_ms);
    LOG_INFO("Proximity: area_ratio=%.2f | Behavior: speed_thresh=%.4f",
             proximity_area_ratio, behavior_approach_speed_thresh);
    LOG_INFO("Record: %s/ %dx%d@%dfps",
             output_dir.c_str(), output_width, output_height, output_fps);
    LOG_INFO("Stream: RTMP=%s (%s) | bitrate=%d",
             enable_rtmp ? "ON" : "OFF", rtmp_url.c_str(), stream_bitrate);
    LOG_INFO("FileSender: %s (port=%d)",
             enable_file_sender ? "ON" : "OFF", file_sender_port);
    LOG_INFO("Gyro: enabled=%s, threshold=%.1f°/s, confirm=%dms, quiet=%dms",
             gyro_enabled ? "true" : "false", gyro_shake_threshold,
             gyro_shake_confirm_ms, gyro_shake_quiet_ms);
    LOG_INFO("System: NPU=core%d, headless=%s, buffer=%d",
             npu_core_mask, headless ? "true" : "false", frame_buffer_size);
    LOG_INFO("============================================");
}

} // namespace lpd
