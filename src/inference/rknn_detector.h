/**
 * @file rknn_detector.h
 * @brief RKNN 模型封装 — NPU 推理
 *
 * 封装:
 *   - rknn_init / rknn_run / rknn_outputs_get 等 RKNN API
 *   - 输入预处理 (RGA resize + cvtcolor, OpenCV 回退)
 *   - 后处理 (NMS, 坐标映射)
 *
 * 参考: demo_multhread_decode_infer_mulmodel/include/rknnPool.hpp
 */

#ifndef LOW_POWER_RKNN_DETECTOR_H
#define LOW_POWER_RKNN_DETECTOR_H

#include "utils/types.h"

#include <string>
#include <vector>
#include <opencv2/opencv.hpp>
#include "rknn_api.h"

namespace lpd {

// 检测框结果 (RKNN 后处理输出)
struct DetectBox {
    float x1, y1, x2, y2;
    float confidence;
    int class_id;
    char class_name[32];
};

struct DetectResult {
    std::vector<DetectBox> boxes;
    int count = 0;
};

class RknnDetector {
public:
    RknnDetector();
    ~RknnDetector();

    /// 初始化: 加载 .rknn 模型
    /// @param model_path   .rknn 模型文件路径
    /// @param npu_core     0=auto, 1=core0, 2=core1, 3=core2
    /// @param conf_thresh  置信度阈值
    /// @param nms_thresh   NMS 阈值
    bool init(const std::string& model_path, int npu_core,
              float conf_thresh, float nms_thresh);

    /// 对 BGR 图像进行推理
    /// @return 检测到的目标框列表
    DetectResult infer(const cv::Mat& bgr_image);

    /// 获取模型输入尺寸
    int getInputWidth()  const { return model_width_; }
    int getInputHeight() const { return model_height_; }

    /// 是否已初始化
    bool isReady() const { return initialized_; }

private:
    /// 预处理: BGR → 缩放到模型输入尺寸 → RGB
    bool preprocess(const cv::Mat& bgr, uint8_t* input_buf);

    /// 后处理: 解析输出 → NMS → 坐标映射
    void postprocess(int img_width, int img_height,
                     const std::vector<void*>& outputs,
                     DetectResult& result);

    rknn_context ctx_ = 0;
    unsigned char* model_data_ = nullptr;
    int model_data_size_ = 0;

    rknn_input_output_num io_num_;
    rknn_tensor_attr* input_attrs_ = nullptr;
    rknn_tensor_attr* output_attrs_ = nullptr;

    int model_width_ = 0;
    int model_height_ = 0;
    int model_channel_ = 3;

    float conf_thresh_ = 0.4f;
    float nms_thresh_ = 0.45f;
    int class_count_ = 1;   // 单类检测 (person)

    uint8_t* input_buffer_ = nullptr;  // 预分配输入内存
    size_t input_size_ = 0;

    bool initialized_ = false;
};

} // namespace lpd

#endif // LOW_POWER_RKNN_DETECTOR_H
