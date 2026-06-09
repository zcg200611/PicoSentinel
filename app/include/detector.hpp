#pragma once

#include "config.hpp"

#include <rknn_api.h>

#include <cstdint>
#include <string>
#include <vector>

// ============================================================================
// 数据结构定义
// ============================================================================

// 最终检测结果：一个被检测到的目标
struct Detection {
    std::string label;   // 类别名称，如 "person"、"fire"
    float score = 0.0f;  // 置信度分数 (0.0 ~ 1.0)
    int x = 0;           // 检测框左上角 x 坐标（原图像素）
    int y = 0;           // 检测框左上角 y 坐标（原图像素）
    int width = 0;       // 检测框宽度（像素）
    int height = 0;      // 检测框高度（像素）
};

// 中间检测框：后处理时使用，存储归一化坐标
struct Box {
    float x1, y1, x2, y2;  // 左上角 (x1,y1) 和右下角 (x2,y2) 坐标
    float score;             // 置信度
    int class_id;            // 类别编号（如 fire=0, smoke=1）
};

// 记录 RKNN 模型输出张量的完整描述信息
// 因为 RV1106 NPU 可能以非标准格式（如 NC1HWC2）输出数据，
// 需要同时记录逻辑形状和物理存储格式，以便正确还原。
struct OutputTensorInfo {
    // --- 逻辑形状（后处理关心的维度） ---
    int channels = 0;   // 通道数（如 144 = 64 框特征 + 80 类别分数）
    int height = 0;     // 高度（如 2100 个预测框）
    int width = 0;      // 宽度（通常为 1）
    int format = 0;     // 逻辑数据排列：NHWC 或 NCHW
    int type = 0;       // 逻辑数据类型：INT8 / UINT8 / FLOAT

    // --- 量化参数 ---
    int zero_point = 0;    // INT8 量化的零点（zero point）
    float scale = 1.0f;   // INT8 量化的缩放因子（scale）

    // --- 逻辑张量大小 ---
    uint32_t size = 0;              // 逻辑元素总字节数
    uint32_t size_with_stride = 0;  // 含对齐填充的总字节数

    // --- 物理存储格式（可能与逻辑格式不同！） ---
    int storage_format = 0;       // 物理排列（可能是 NC1HWC2）
    int storage_type = 0;         // 物理数据类型
    int storage_zero_point = 0;   // 物理量化零点
    float storage_scale = 1.0f;   // 物理量化缩放因子
    uint32_t storage_size = 0;              // 物理存储字节数
    uint32_t storage_size_with_stride = 0;  // 含对齐的物理字节数

    // NC1HWC2 格式专用维度（RV1106 特有输出格式）
    int storage_c1 = 0;       // C1 维度（通道分块数）
    int storage_height = 0;   // 物理高度
    int storage_width = 0;    // 物理宽度
    int storage_c2 = 0;       // C2 维度（通道块大小，通常为 16）

    // 保存 query 返回的原始 rknn_tensor_attr（用于 set_io_mem，不对 pass_through 等字段做修改）
    rknn_tensor_attr native_attr;
};

// ============================================================================
// 检测器类：封装 RKNN 模型加载、图像预处理、推理和后处理全流程
// ============================================================================
class Detector {
public:
    explicit Detector(ModelConfig config);
    ~Detector();

    // 禁止拷贝（RKNN context 不可共享）
    Detector(const Detector&) = delete;
    Detector& operator=(const Detector&) = delete;

    // 初始化：加载标签文件 + 初始化 RKNN 模型
    // 即使 RKNN 初始化失败（如 host 端没有 NPU），也会返回 true，
    // 只是 rknn_available_ 会被设为 false
    bool initialize();

    // 对一张图片执行检测，返回所有检测到的目标列表
    std::vector<Detection> detect_image(const std::string& image_path);
    std::vector<Detection> detect_rgb(const uint8_t* rgb_data, int img_w, int img_h);

private:
    // ---- 初始化 ----
    bool load_labels(const std::string& path);  // 读取标签文件
    bool init_rknn();                           // 加载 RKNN 模型 + 查询张量属性

    // ---- 推理 ----
    bool run_inference(const uint8_t* rgb_data, int img_w, int img_h);
    std::vector<Detection> run_rknn_on_rgb(const uint8_t* rgb_data, int img_w, int img_h);

    // ---- 预处理：把原始图片变成模型能接受的 INT8 张量 ----
    struct LetterboxInfo {
        float scale;       // 缩放比例
        int pad_left;      // 左边填充宽度
        int pad_top;       // 上边填充高度
    };
    // 等比缩放 + 灰色填充，使图片符合模型输入尺寸
    uint8_t* resize_letterbox(const uint8_t* src, int src_w, int src_h,
                              int target_w, int target_h,
                              LetterboxInfo& info);
    // 将 uint8 像素值量化为 int8（rknn 模型输入要求）
    int8_t* quantize_input_int8(const uint8_t* hwc_data, int w, int h);

    // ---- 后处理：把模型输出变成检测框 ----
    // 单输出后处理（DFL 已在 ONNX 中完成的模型使用此路径）
    std::vector<Detection> postprocess(const float* output, int orig_w, int orig_h,
                                       const LetterboxInfo& letterbox);
    // 多输出（6 个头）后处理：DFL 在 C++ 端计算（RV1106 推荐路径）
    std::vector<Detection> postprocess_raw_heads(const std::vector<const float*>& outputs,
                                                 int orig_w, int orig_h,
                                                 const LetterboxInfo& letterbox);
    // 从原始输出张量中取一个元素（处理 NHWC/NCHW 两种排列）
    float raw_output_at(const float* output, const OutputTensorInfo& info,
                        int channel, int y, int x) const;

    // ---- NMS（非极大值抑制） ----
    static float iou(const Box& a, const Box& b);   // 计算两个框的交并比
    static std::vector<Box> nms(const std::vector<Box>& boxes, float threshold);

    // ---- 成员变量 ----
    ModelConfig config_;                  // 模型配置（路径、阈值等）
    std::vector<std::string> labels_;     // 类别标签列表

    // ---- RKNN 运行时状态 ----
    void* rknn_ctx_ = nullptr;           // RKNN context 句柄（NPU 推理的核心对象）
    int model_input_w_ = 0;              // 模型要求的输入宽度（如 320）
    int model_input_h_ = 0;              // 模型要求的输入高度（如 320）
    int model_input_format_ = 1;         // 输入数据排列：NHWC=1, NCHW=0
    int model_input_type_ = 2;           // 输入数据类型：INT8=2
    int model_input_zp_ = 0;             // 输入量化零点
    float model_input_scale_ = 1.0f;     // 输入量化缩放因子
    uint32_t model_input_size_ = 0;      // 输入张量逻辑大小（字节）
    uint32_t model_input_size_with_stride_ = 0;  // 含对齐的输入大小
    int model_output_count_ = 0;         // 输出张量数量（1 或 6）
    int model_output_channels_ = 0;      // 输出通道数（84 或 144）
    int model_output_n_pred_ = 0;        // 预测框数量（如 2100）
    std::vector<OutputTensorInfo> output_tensors_;  // 每个输出张量的完整描述

    // 保存 query 返回的原始输入属性，set_io_mem 时直接复用
    rknn_tensor_attr native_input_attr_;

    bool rknn_available_ = false;        // RKNN 推理是否可用
};
