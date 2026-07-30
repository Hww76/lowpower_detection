/**
 * @file rknn_detector.cpp
 * @brief RKNN NPU 检测器 — YOLOv8 推理 + RGA 预处理
 *
 * 参考: multhread_decode_infer_mulmodel/include/rknnPool.hpp (rknn_lite::interf)
 *       face_detection/deploy_rk3588.py  (YOLOv8 postprocess)
 *
 * 输入:  任意分辨率 BGR cv::Mat
 * 处理:  RGA imresize(→640×640) + imcvtcolor(BGR→RGB), CPU fallback
 * 推理:  rknn_run → YOLOv8 输出 (1,84,8400)
 * 输出:  DetectResult (坐标 → 640×640 像素空间)
 */

#include "inference/rknn_detector.h"
#include "utils/rga_helper.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cmath>

namespace lpd {

// ================================================================
// 构造函数 / 析构函数
// ================================================================

RknnDetector::RknnDetector() = default;

RknnDetector::~RknnDetector() {
    if (ctx_ != 0) {
        rknn_destroy(ctx_);
        ctx_ = 0;
    }
    if (model_data_) {
        free(model_data_);
        model_data_ = nullptr;
    }
    delete[] input_attrs_;
    delete[] output_attrs_;
    delete[] input_buffer_;
}

// ================================================================
// 初始化
// ================================================================

bool RknnDetector::init(const std::string& model_path, int npu_core,
                         float conf_thresh, float nms_thresh) {
    conf_thresh_ = conf_thresh;
    nms_thresh_  = nms_thresh;

    // 1. 加载模型文件
    FILE* fp = fopen(model_path.c_str(), "rb");
    if (!fp) {
        fprintf(stderr, "[RknnDetector] 无法打开模型: %s\n", model_path.c_str());
        return false;
    }
    fseek(fp, 0, SEEK_END);
    model_data_size_ = static_cast<int>(ftell(fp));
    fseek(fp, 0, SEEK_SET);

    model_data_ = static_cast<unsigned char*>(malloc(model_data_size_));
    if (!model_data_ || fread(model_data_, 1, model_data_size_, fp) != (size_t)model_data_size_) {
        fprintf(stderr, "[RknnDetector] 读取模型失败\n");
        fclose(fp);
        return false;
    }
    fclose(fp);

    // 2. 初始化 RKNN
    int ret = rknn_init(&ctx_, model_data_, model_data_size_, 0, nullptr);
    if (ret < 0) {
        fprintf(stderr, "[RknnDetector] rknn_init 失败 ret=%d\n", ret);
        return false;
    }

    // 3. 设置 NPU 核心
    rknn_core_mask core_mask = RKNN_NPU_CORE_AUTO;
    if (npu_core == 1) core_mask = RKNN_NPU_CORE_0;
    else if (npu_core == 2) core_mask = RKNN_NPU_CORE_1;
    else if (npu_core == 3) core_mask = RKNN_NPU_CORE_2;
    ret = rknn_set_core_mask(ctx_, core_mask);
    if (ret < 0) {
        fprintf(stderr, "[RknnDetector] rknn_set_core_mask 失败 ret=%d\n", ret);
        return false;
    }

    // 4. 查询 SDK 版本
    rknn_sdk_version version;
    ret = rknn_query(ctx_, RKNN_QUERY_SDK_VERSION, &version, sizeof(version));
    if (ret < 0) {
        fprintf(stderr, "[RknnDetector] rknn_query SDK 失败\n");
        return false;
    }
    fprintf(stdout, "[RknnDetector] RKNN SDK: %s, API: %s\n",
            version.api_version, version.api_version);

    // 5. 查询输入输出信息
    ret = rknn_query(ctx_, RKNN_QUERY_IN_OUT_NUM, &io_num_, sizeof(io_num_));
    if (ret < 0) {
        fprintf(stderr, "[RknnDetector] 查询 IO 数量失败\n");
        return false;
    }

    input_attrs_ = new rknn_tensor_attr[io_num_.n_input];
    memset(input_attrs_, 0, io_num_.n_input * sizeof(rknn_tensor_attr));
    for (uint32_t i = 0; i < io_num_.n_input; i++) {
        input_attrs_[i].index = i;
        ret = rknn_query(ctx_, RKNN_QUERY_INPUT_ATTR, &input_attrs_[i],
                         sizeof(rknn_tensor_attr));
        if (ret < 0) {
            fprintf(stderr, "[RknnDetector] 查询输入属性失败\n");
            return false;
        }
    }

    output_attrs_ = new rknn_tensor_attr[io_num_.n_output];
    memset(output_attrs_, 0, io_num_.n_output * sizeof(rknn_tensor_attr));
    for (uint32_t i = 0; i < io_num_.n_output; i++) {
        output_attrs_[i].index = i;
        ret = rknn_query(ctx_, RKNN_QUERY_OUTPUT_ATTR, &output_attrs_[i],
                         sizeof(rknn_tensor_attr));
        if (ret < 0) {
            fprintf(stderr, "[RknnDetector] 查询输出属性失败\n");
            return false;
        }
    }

    // 6. 提取模型输入尺寸
    if (input_attrs_[0].fmt == RKNN_TENSOR_NCHW) {
        model_channel_ = input_attrs_[0].dims[1];
        model_height_  = input_attrs_[0].dims[2];
        model_width_   = input_attrs_[0].dims[3];
    } else {
        model_height_  = input_attrs_[0].dims[1];
        model_width_   = input_attrs_[0].dims[2];
        model_channel_ = input_attrs_[0].dims[3];
    }
    fprintf(stdout, "[RknnDetector] 模型输入: %d×%d×%d\n",
            model_width_, model_height_, model_channel_);

    // 7. 预分配输入 buffer
    input_size_ = static_cast<size_t>(model_width_) * model_height_ * model_channel_;
    input_buffer_ = new uint8_t[input_size_];

    initialized_ = true;
    fprintf(stdout, "[RknnDetector] 初始化完成, NPU core=%d\n", npu_core);
    return true;
}

// ================================================================
// 推理
// ================================================================

DetectResult RknnDetector::infer(const cv::Mat& bgr_image) {
    DetectResult result;
    if (!initialized_ || bgr_image.empty()) return result;

    int img_width  = bgr_image.cols;
    int img_height = bgr_image.rows;

    // ---- 预处理 ----
    if (!preprocess(bgr_image, input_buffer_)) {
        fprintf(stderr, "[RknnDetector] 预处理失败\n");
        return result;
    }

    // ---- 设置输入 ----
    rknn_input inputs[1];
    memset(inputs, 0, sizeof(inputs));
    inputs[0].index        = 0;
    inputs[0].type         = RKNN_TENSOR_UINT8;
    inputs[0].size         = static_cast<uint32_t>(input_size_);
    inputs[0].fmt          = RKNN_TENSOR_NHWC;
    inputs[0].buf          = input_buffer_;
    inputs[0].pass_through = 0;

    int ret = rknn_inputs_set(ctx_, io_num_.n_input, inputs);
    if (ret < 0) {
        fprintf(stderr, "[RknnDetector] rknn_inputs_set 失败 ret=%d\n", ret);
        return result;
    }

    // ---- 推理 ----
    ret = rknn_run(ctx_, nullptr);
    if (ret < 0) {
        fprintf(stderr, "[RknnDetector] rknn_run 失败 ret=%d\n", ret);
        return result;
    }

    // ---- 获取输出 ----
    std::vector<void*> outputs(io_num_.n_output);
    rknn_output* rk_outputs = new rknn_output[io_num_.n_output];
    memset(rk_outputs, 0, io_num_.n_output * sizeof(rknn_output));
    for (uint32_t i = 0; i < io_num_.n_output; i++) {
        // 取 float 输出，避免手动反量化和输出 tensor 类型不一致导致后处理全 0。
        rk_outputs[i].want_float = 1;
    }

    ret = rknn_outputs_get(ctx_, io_num_.n_output, rk_outputs, nullptr);
    if (ret < 0) {
        fprintf(stderr, "[RknnDetector] rknn_outputs_get 失败 ret=%d\n", ret);
        delete[] rk_outputs;
        return result;
    }

    for (uint32_t i = 0; i < io_num_.n_output; i++) {
        outputs[i] = rk_outputs[i].buf;
    }

    // ---- 后处理 ----
    postprocess(img_width, img_height, outputs, result);

    // ---- 释放输出 ----
    rknn_outputs_release(ctx_, io_num_.n_output, rk_outputs);
    delete[] rk_outputs;

    return result;
}

// ================================================================
// 预处理: BGR 任意分辨率 → 模型输入 (640×640 RGB)
// ================================================================

bool RknnDetector::preprocess(const cv::Mat& bgr, uint8_t* input_buf) {
    int img_w = bgr.cols, img_h = bgr.rows;
    int mw = model_width_, mh = model_height_;

    // 尝试 RGA: resize + cvtColor 一步到位到模型大小
    RgaHelper& rga = RgaHelper::get();
    size_t rgb_bytes = static_cast<size_t>(mw) * mh * 3;

    if (rga.isAvailable()) {
        // Step 1: RGA resize → 模型尺寸 BGR
        cv::Mat resized_bgr(mh, mw, CV_8UC3);
        if (rga.resize(bgr, resized_bgr)) {
            // Step 2: RGA cvtColor BGR→RGB
            cv::Mat resized_rgb(mh, mw, CV_8UC3);
            if (rga.cvtColor(resized_bgr, resized_rgb, cv::COLOR_BGR2RGB)) {
                std::memcpy(input_buf, resized_rgb.data, rgb_bytes);
                return true;
            }
        }
    }

    // CPU fallback
    cv::Mat img;
    if (img_w != mw || img_h != mh) {
        cv::resize(bgr, img, cv::Size(mw, mh));
    } else {
        img = bgr;
    }
    cv::cvtColor(img, img, cv::COLOR_BGR2RGB);
    std::memcpy(input_buf, img.data, rgb_bytes);
    return true;
}

// ================================================================
// 后处理: 解析输出 → NMS → 坐标映射
// ================================================================

// YOLOv8 输出形状: (1, 84, 8400) 或 3×不同尺度输出
// 84 = 4(bbox cx,cy,w,h) + 80(classes)
// 坐标归一化到 [0,1]，需映射到 640×640 像素空间

// NMS 实现
static std::vector<int> nmsBoxes(const std::vector<DetectBox>& boxes,
                                  float iou_thresh) {
    std::vector<int> keep;
    std::vector<size_t> idx(boxes.size());
    for (size_t i = 0; i < boxes.size(); i++) idx[i] = i;

    std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
        return boxes[a].confidence > boxes[b].confidence;
    });

    std::vector<bool> suppressed(boxes.size(), false);

    for (size_t i = 0; i < idx.size(); i++) {
        size_t ii = idx[i];
        if (suppressed[ii]) continue;
        keep.push_back(static_cast<int>(ii));

        for (size_t j = i + 1; j < idx.size(); j++) {
            size_t jj = idx[j];
            if (suppressed[jj]) continue;

            float ix1 = std::max(boxes[ii].x1, boxes[jj].x1);
            float iy1 = std::max(boxes[ii].y1, boxes[jj].y1);
            float ix2 = std::min(boxes[ii].x2, boxes[jj].x2);
            float iy2 = std::min(boxes[ii].y2, boxes[jj].y2);
            float iw = std::max(0.0f, ix2 - ix1);
            float ih = std::max(0.0f, iy2 - iy1);
            float inter = iw * ih;

            float area_a = (boxes[ii].x2 - boxes[ii].x1) * (boxes[ii].y2 - boxes[ii].y1);
            float area_b = (boxes[jj].x2 - boxes[jj].x1) * (boxes[jj].y2 - boxes[jj].y1);
            float iou = inter / (area_a + area_b - inter + 1e-6f);

            if (iou > iou_thresh) suppressed[jj] = true;
        }
    }
    return keep;
}

void RknnDetector::postprocess(int img_width, int img_height,
                                const std::vector<void*>& outputs,
                                DetectResult& result) {
    // 标准 YOLOv8 ONNX 输出: (1, 84, 8400) → int8 量化值
    // 从 output_attrs_ 获取量化参数
    if (io_num_.n_output < 1) return;

    int model_w = model_width_;
    int model_h = model_height_;

    // 假设第一个输出是主要检测输出。上游 rknn_outputs_get 使用 want_float=1，
    // 这里按 float 解析，兼容 YOLOv8 常见 [1,84,8400] / [1,8400,84] / [8400,84]。
    float* out_data = static_cast<float*>(outputs[0]);
    if (!out_data) return;

    int num_anchors = 8400;
    int num_values  = 84;
    bool values_first = true;  // true: [84,8400]，false: [8400,84]

    int dim_count = output_attrs_[0].n_dims;
    if (dim_count >= 3) {
        int d1 = output_attrs_[0].dims[1];
        int d2 = output_attrs_[0].dims[2];
        if (d1 <= 256 && d2 > d1) {
            num_values = d1;
            num_anchors = d2;
            values_first = true;
        } else {
            num_anchors = d1;
            num_values = d2;
            values_first = false;
        }
    } else if (dim_count >= 2) {
        int d0 = output_attrs_[0].dims[0];
        int d1 = output_attrs_[0].dims[1];
        if (d0 <= 256 && d1 > d0) {
            num_values = d0;
            num_anchors = d1;
            values_first = true;
        } else {
            num_anchors = d0;
            num_values = d1;
            values_first = false;
        }
    }

    static bool shape_logged = false;
    if (!shape_logged) {
        shape_logged = true;
        fprintf(stdout, "[RknnDetector] output0 dims:");
        for (int i = 0; i < output_attrs_[0].n_dims; ++i) {
            fprintf(stdout, " %d", output_attrs_[0].dims[i]);
        }
        fprintf(stdout, " | layout=%s anchors=%d values=%d\n",
                values_first ? "values-first" : "anchors-first", num_anchors, num_values);
    }

    auto at = [&](int a, int v) -> float {
        return values_first ? out_data[v * num_anchors + a]
                            : out_data[a * num_values + v];
    };

    std::vector<DetectBox> boxes;

    for (int a = 0; a < num_anchors; a++) {
        float cx = at(a, 0);
        float cy = at(a, 1);
        float bw = at(a, 2);
        float bh = at(a, 3);

        float max_conf = 0.0f;
        int best_cls = 0;
        for (int c = 0; c < num_values - 4; c++) {
            float conf = at(a, 4 + c);
            if (conf > max_conf) {
                max_conf = conf;
                best_cls = c;
            }
        }

        if (max_conf < conf_thresh_) continue;

        // YOLOv8 RKNN 常见输出坐标已经是模型输入像素空间；若是 0~1 归一化，再放大到模型尺寸。
        if (cx <= 1.5f && cy <= 1.5f && bw <= 1.5f && bh <= 1.5f) {
            cx *= model_w;
            bw *= model_w;
            cy *= model_h;
            bh *= model_h;
        }

        float x1 = cx - bw / 2.0f;
        float y1 = cy - bh / 2.0f;
        float x2 = cx + bw / 2.0f;
        float y2 = cy + bh / 2.0f;

        DetectBox box;
        box.x1         = std::max(0.0f, x1);
        box.y1         = std::max(0.0f, y1);
        box.x2         = std::min(static_cast<float>(model_w), x2);
        box.y2         = std::min(static_cast<float>(model_h), y2);
        box.confidence = max_conf;
        box.class_id   = best_cls;

        // 类别名 (COCO)
        const char* names[] = {
            "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train",
            "truck", "boat", "traffic light", "fire hydrant", "stop sign",
            "parking meter", "bench", "bird", "cat", "dog", "horse", "sheep",
            "cow", "elephant", "bear", "zebra", "giraffe", "backpack", "umbrella",
            "handbag", "tie", "suitcase", "frisbee", "skis", "snowboard",
            "sports ball", "kite", "baseball bat", "baseball glove", "skateboard",
            "surfboard", "tennis racket", "bottle", "wine glass", "cup", "fork",
            "knife", "spoon", "bowl", "banana", "apple", "sandwich", "orange",
            "broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair",
            "couch", "potted plant", "bed", "dining table", "toilet", "tv",
            "laptop", "mouse", "remote", "keyboard", "cell phone", "microwave",
            "oven", "toaster", "sink", "refrigerator", "book", "clock", "vase",
            "scissors", "teddy bear", "hair drier", "toothbrush"
        };
        if (best_cls >= 0 && best_cls < 80) {
            snprintf(box.class_name, sizeof(box.class_name), "%s", names[best_cls]);
        } else {
            snprintf(box.class_name, sizeof(box.class_name), "cls_%d", best_cls);
        }

        boxes.push_back(box);
    }

    // NMS
    auto keep = nmsBoxes(boxes, nms_thresh_);
    for (int i : keep) {
        result.boxes.push_back(boxes[i]);
    }
    result.count = static_cast<int>(result.boxes.size());
}

} // namespace lpd
