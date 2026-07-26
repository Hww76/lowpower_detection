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

CaptureMode AppConfig::parseCaptureMode(const std::string& s) {
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    if (lower == "file" || lower == "mp4" || lower == "file_mp4")
        return CaptureMode::FILE_MP4;
    return CaptureMode::CAMERA;  // 默认摄像头
}

const char* AppConfig::captureModeStr(CaptureMode m) {
    switch (m) {
        case CaptureMode::CAMERA:  return "camera";
        case CaptureMode::FILE_MP4: return "file";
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
    else if (key == "alert_hold_frames")    alert_hold_frames = std::atoi(value.c_str());
    else if (key == "alert_cooldown_sec")   alert_cooldown_sec = std::atof(value.c_str());
    // ---- 录像 ----
    else if (key == "output_dir")           output_dir = value;
    else if (key == "output_fps")           output_fps = std::atoi(value.c_str());
    else if (key == "output_width")         output_width = std::atoi(value.c_str());
    else if (key == "output_height")        output_height = std::atoi(value.c_str());
    // ---- 推流 ----
    else if (key == "rtmp_url")             rtmp_url = value;
    else if (key == "rtsp_url")             rtsp_url = value;
    else if (key == "stream_bitrate")       stream_bitrate = std::atoi(value.c_str());
    else if (key == "enable_rtmp")          enable_rtmp = parseBool(value, true);
    else if (key == "enable_rtsp")          enable_rtsp = parseBool(value, false);
    // ---- 行为 ----
    else if (key == "behavior_approach_speed_thresh") behavior_approach_speed_thresh = std::atof(value.c_str());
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
    if (loadFromFile("default.config")) return true;

    LOG_ERROR("未找到配置文件。请设置 LPD_CONFIG 或放置 default.config");
    return false;
}

void AppConfig::applyDefaults() {
    for (auto& cam : cameras) {
        if (cam.width <= 0)   cam.width = 1920;
        if (cam.height <= 0)  cam.height = 1080;
        if (cam.fps <= 0)     cam.fps = 25;
        if (cam.codec.empty()) cam.codec = "h264";
    }
    if (cameras.empty()) {
        CameraConfig cam;
        cam.name = "camera0";
        cam.url = "/dev/video0";
        cam.mode = CaptureMode::CAMERA;
        cameras.push_back(cam);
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
        LOG_INFO("  [%zu] %s: mode=%s, url=%s, %dx%d@%dfps [%s]",
                 i, c.name.c_str(), captureModeStr(c.mode),
                 c.url.c_str(), c.width, c.height, c.fps, c.codec.c_str());
    }
    LOG_INFO("Model: %s (size=%d, conf=%.2f, nms=%.2f)",
             model_path.c_str(), img_size, conf_threshold, nms_threshold);
    LOG_INFO("Watch: skip=%d | Alert: skip=%d, hold=%d, cooldown=%.1fs",
             watch_frame_skip, alert_frame_skip, alert_hold_frames, alert_cooldown_sec);
    LOG_INFO("Proximity: area_ratio=%.2f | Behavior: speed_thresh=%.4f",
             proximity_area_ratio, behavior_approach_speed_thresh);
    LOG_INFO("Record: %s/ %dx%d@%dfps",
             output_dir.c_str(), output_width, output_height, output_fps);
    LOG_INFO("Stream: RTMP=%s (%s) | bitrate=%d",
             enable_rtmp ? "ON" : "OFF", rtmp_url.c_str(), stream_bitrate);
    LOG_INFO("System: NPU=core%d, headless=%s, buffer=%d",
             npu_core_mask, headless ? "true" : "false", frame_buffer_size);
    LOG_INFO("============================================");
}

} // namespace lpd
