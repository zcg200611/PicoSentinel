#pragma once

#include "config.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct Detection {
    std::string label;
    float score = 0.0f;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct Box {
    float x1, y1, x2, y2;
    float score;
    int class_id;
};

struct OutputTensorInfo {
    int channels = 0;
    int height = 0;
    int width = 0;
    int format = 0;
    int type = 0;
    int zero_point = 0;
    float scale = 1.0f;
    uint32_t size = 0;
    uint32_t size_with_stride = 0;
    int storage_format = 0;
    int storage_type = 0;
    int storage_zero_point = 0;
    float storage_scale = 1.0f;
    uint32_t storage_size = 0;
    uint32_t storage_size_with_stride = 0;
    int storage_c1 = 0;
    int storage_height = 0;
    int storage_width = 0;
    int storage_c2 = 0;
};

class Detector {
public:
    explicit Detector(ModelConfig config);
    ~Detector();

    Detector(const Detector&) = delete;
    Detector& operator=(const Detector&) = delete;

    bool initialize();
    std::vector<Detection> detect_image(const std::string& image_path);

private:
    bool load_labels(const std::string& path);
    bool init_rknn();
    bool run_inference(const uint8_t* rgb_data, int img_w, int img_h);
    std::vector<Detection> run_rknn_on_rgb(const uint8_t* rgb_data, int img_w, int img_h);

    // 预处理
    struct LetterboxInfo {
        float scale;
        int pad_left, pad_top;
    };
    uint8_t* resize_letterbox(const uint8_t* src, int src_w, int src_h,
                              int target_w, int target_h,
                              LetterboxInfo& info);
    int8_t* quantize_input_int8(const uint8_t* hwc_data, int w, int h);

    // 后处理
    std::vector<Detection> postprocess(const float* output, int orig_w, int orig_h,
                                       const LetterboxInfo& letterbox);
    std::vector<Detection> postprocess_raw_heads(const std::vector<const float*>& outputs,
                                                 int orig_w, int orig_h,
                                                 const LetterboxInfo& letterbox);
    float raw_output_at(const float* output, const OutputTensorInfo& info,
                        int channel, int y, int x) const;
    static float iou(const Box& a, const Box& b);
    static std::vector<Box> nms(const std::vector<Box>& boxes, float threshold);

    ModelConfig config_;
    std::vector<std::string> labels_;

    // RKNN 状态
    void* rknn_ctx_ = nullptr;
    int model_input_w_ = 0;
    int model_input_h_ = 0;
    int model_input_format_ = 1;
    int model_input_type_ = 2;
    int model_input_zp_ = 0;
    float model_input_scale_ = 1.0f;
    uint32_t model_input_size_ = 0;
    uint32_t model_input_size_with_stride_ = 0;
    int model_output_count_ = 0;
    int model_output_channels_ = 0;
    int model_output_n_pred_ = 0;
    std::vector<OutputTensorInfo> output_tensors_;
    bool rknn_available_ = false;
};
