// ============================================================================
// 安全检测终端 — YOLOv8n RKNN 检测器（RV1106 NPU）
// ============================================================================
//
// 本文件是 AI 推理的核心，负责把一张 RGB 图片变成检测结果。
// 整体数据流：
//
//   输入图片 (JPG/PNG)
//       │
//       ▼
//   [1] 加载 & 缩放 ── stb_image 加载 → 双线性插值缩放 → letterbox 填充
//       │                                           (保持原图比例 + 灰边)
//       ▼
//   [2] 量化 ─── uint8(0~255) → int8(-128~127)
//       │          公式: q = round(normalized / scale) + zero_point
//       ▼
//   [3] NPU 推理 ── rknn_run()  在 RV1106 NPU 上执行 YOLOv8n 模型
//       │
//       ▼
//   [4] 反量化 ─── int8 → float (使用模型输出的 scale 和 zero_point)
//       │
//       ▼
//   [5] 后处理 ─── 遍历 2100 个预测 → DFL 解码边界框 → 阈值过滤
//       │          → NMS 去重 → 坐标映射回原图 → 输出 Detection 列表
//       ▼
//   检测结果 (vector<Detection>)
//
// 两种输出模式：
//   - 6 输出头（raw heads）：DFL 计算在 C++ 端完成（推荐，避免 ONNX int64 问题）
//   - 1 输出头（fused）：DFL 已在 ONNX 模型中完成
//
// RV1106 特有注意事项：
//   - NPU 不支持 Gather 的 int64 索引 → DFL 需移除到 C++ 处理
//   - 输入必须手动量化为 INT8（runtime 不自动转换）
//   - 输出可能是 NC1HWC2 格式（非标准排列），需要特殊反量化
//   - 使用 rknn_set_io_mem 零拷贝接口（比 rknn_inputs_set 更可靠）
// ============================================================================

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "detector.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <utility>

#include <rknn_api.h>

// rknn_mem_sync 在 librknnmrt.so 中存在但头文件未声明（RV1106 特定 API）
// RKNN_MEM_SYNC_TO_DEVICE = 0：同步 CPU cache → NPU（输入前调用）
// RKNN_MEM_SYNC_FROM_DEVICE = 1：同步 NPU → CPU cache（输出后调用）
#define RKNN_MEM_SYNC_TO_DEVICE   0
#define RKNN_MEM_SYNC_FROM_DEVICE 1
#ifdef __arm__
extern "C" int rknn_mem_sync(rknn_context ctx, rknn_tensor_mem* mem, int direction);
#endif

// ---------------------------------------------------------------------------
// 匿名命名空间：文件内部使用的辅助常量和工具函数
// ---------------------------------------------------------------------------

namespace {

constexpr int kYolov8RegMax = 16;      // YOLOv8 DFL 的最大区间数（reg_max=16）
                                        // DFL 用 16 个 bin 来表示边界框的偏移量
constexpr float kNeutralScoreEpsilon = 0.0001f;  // sigmoid(0)=0.5，低于此边界不作为有效检测

// ---- 模型文件指纹（用于调试时确认模型版本） ----
struct FileFingerprint {
    bool ok = false;
    uint64_t size = 0;                           // 文件大小（字节）
    uint32_t fnv1a = 2166136261u;                // FNV-1a 哈希初始值
};

// ---- 数值工具函数 ----

// 将值 v 限制在 [lo, hi] 区间内
// 例如：clamp(5, 0, 10) = 5, clamp(-2, 0, 10) = 0, clamp(15, 0, 10) = 10
float clamp(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// Sigmoid 激活函数：把任意实数映射到 (0, 1) 区间
// 公式：sigmoid(x) = 1 / (1 + e^(-x))
// 在 YOLO 中用于把原始 logit 转换为概率分数
float sigmoid(float value)
{
    return 1.0f / (1.0f + std::exp(-value));
}

bool is_implausible_person_box(float x1, float y1, float x2, float y2,
                               int image_w, int image_h)
{
    if (image_w <= 0 || image_h <= 0) {
        return false;
    }

    const float box_w = std::max(0.0f, x2 - x1);
    const float box_h = std::max(0.0f, y2 - y1);
    const float width_ratio = box_w / static_cast<float>(image_w);
    const float height_ratio = box_h / static_cast<float>(image_h);
    const float area_ratio = (box_w * box_h) /
        (static_cast<float>(image_w) * static_cast<float>(image_h));
    const bool touches_edges =
        y1 <= 2.0f || x1 <= 2.0f ||
        x2 >= static_cast<float>(image_w) - 3.0f ||
        y2 >= static_cast<float>(image_h) - 3.0f;

    if (width_ratio > 0.80f && height_ratio > 0.95f && area_ratio > 0.70f) {
        return true;
    }
    if (area_ratio > 0.85f && (width_ratio > 0.90f || height_ratio > 0.90f)) {
        return true;
    }
    return touches_edges && area_ratio > 0.78f && height_ratio > 0.92f;
}

std::string label_for_class(const std::vector<std::string>& labels, int class_id)
{
    if (class_id >= 0 && class_id < static_cast<int>(labels.size())) {
        return labels[static_cast<size_t>(class_id)];
    }
    return "class_" + std::to_string(class_id);
}

// ---- 量化：把 uint8 像素值 (0~255) 转为 int8 (-128~127) ----
//
// 为什么需要量化？
//   RV1106 NPU 使用 INT8 精度做推理（比 FP32 快，内存占用小）。
//   输入图片是 uint8 (0~255)，必须先转为 int8。
//
// 量化公式（非对称仿射量化）：
//   1. 归一化：normalized = pixel / 255.0    （把 0~255 映射到 0~1）
//   2. 量化：  q = round(normalized / scale) + zero_point
//   3. 裁剪：  q = clip(q, -128, 127)
//
// 特殊处理：如果 scale <= 0（模型没配置量化参数），
//   直接用 pixel - 128 映射（对称量化，zero_point=0）
int8_t quantize_u8_to_i8(uint8_t value, float scale, int zero_point)
{
    if (scale <= 0.0f) {
        // 无有效 scale 时退化为简单映射
        return static_cast<int8_t>(static_cast<int>(value) - 128);
    }

    const float normalized = static_cast<float>(value) / 255.0f;
    const int quantized = static_cast<int>(std::round(normalized / scale)) + zero_point;
    const int clipped = std::max(-128, std::min(127, quantized));
    return static_cast<int8_t>(clipped);
}

// ---- 文件指纹：用 FNV-1a 哈希算法计算模型文件的"数字指纹" ----
//
// 用途：调试时快速确认板端部署的 .rknn 文件是否和主机上的版本一致。
// FNV-1a 是一种简单快速的哈希算法，适合计算文件摘要。
// 算法：hash = (hash XOR byte) * 16777619（32 位无符号整数，允许溢出）
FileFingerprint fingerprint_file(const std::string& path)
{
    FileFingerprint fp;
    std::ifstream file(path, std::ios::binary);
    if (!file) return fp;  // 文件打开失败，返回 ok=false

    char buffer[4096];
    while (file) {
        file.read(buffer, sizeof(buffer));
        const std::streamsize n = file.gcount();
        for (std::streamsize i = 0; i < n; ++i) {
            fp.fnv1a ^= static_cast<uint8_t>(buffer[i]);  // XOR
            fp.fnv1a *= 16777619u;                         // 乘法
        }
        fp.size += static_cast<uint64_t>(n);
    }

    fp.ok = true;
    return fp;
}


// ---- 双线性插值：对单通道做缩放 ----
//
// 为什么要双线性插值？
//   简单的最邻近插值会产生锯齿边缘；双线性插值考虑目标像素周围
//   4 个源像素的加权平均，图像更平滑，检测精度更高。
//
// 工作原理（以 1D 为例）：
//   目标位置 x 对应源图位置 sx。
//   sx 通常不是整数，落在 sx0 和 sx1 之间。
//   小数部分 fx = sx - sx0。
//   结果 = src[sx0] * (1-fx) + src[sx1] * fx
//
//   2D 就是先在水平方向做两次 1D 插值，再在垂直方向做一次。
//
// 参数说明：
//   src/src_w/src_h: 源图像数据及宽高
//   dst/dst_w/dst_h: 目标缓冲区及宽高
//   channel: 总通道数（RGB=3）
//   c:       当前处理的通道（0=R, 1=G, 2=B）
void resize_channel(const uint8_t* src, int src_w, int src_h,
                    uint8_t* dst, int dst_w, int dst_h, int channel, int c)
{
    // 缩放比例：源图像素 / 目标图像素
    const float scale_x = static_cast<float>(src_w) / dst_w;
    const float scale_y = static_cast<float>(src_h) / dst_h;

    for (int dy = 0; dy < dst_h; ++dy) {
        // 目标行 dy 对应的源图浮点行号
        float sy = dy * scale_y;
        int sy0 = static_cast<int>(sy);                           // 整数部分
        int sy1 = std::min(sy0 + 1, src_h - 1);                   // 下一行（不越界）
        float fy = sy - sy0;                                       // 小数部分

        for (int dx = 0; dx < dst_w; ++dx) {
            float sx = dx * scale_x;
            int sx0 = static_cast<int>(sx);
            int sx1 = std::min(sx0 + 1, src_w - 1);
            float fx = sx - sx0;

            // 水平插值（上排和下排各算一次）
            float a = src[(sy0 * src_w + sx0) * channel + c] * (1.f - fx)
                    + src[(sy0 * src_w + sx1) * channel + c] * fx;
            float b = src[(sy1 * src_w + sx0) * channel + c] * (1.f - fx)
                    + src[(sy1 * src_w + sx1) * channel + c] * fx;

            // 垂直插值（上下两排加权平均）
            dst[(dy * dst_w + dx) * channel + c] = static_cast<uint8_t>(a * (1.f - fy) + b * fy);
        }
    }
}

} // 匿名命名空间结束

// ============================================================================
// 检测器类：构造 & 析构
// ============================================================================

Detector::Detector(ModelConfig config)
    : config_(std::move(config))
{
    // 构造函数只保存配置，不做重操作。
    // 真正的初始化在 initialize() 中完成。
}

Detector::~Detector()
{
    // 销毁 RKNN context，释放 NPU 资源。
    // 只有定义了 USE_RKNN（板端编译）时才会真正调用 rknn_destroy。
#ifdef USE_RKNN
    if (rknn_ctx_) {
        rknn_destroy(reinterpret_cast<uintptr_t>(rknn_ctx_));
    }
#endif
}

// ============================================================================
// 初始化
// ============================================================================

bool Detector::initialize()
{
    // 第一步：加载类别标签文件
    if (!load_labels(config_.labels)) {
        std::cerr << "failed to load labels: " << config_.labels << '\n';
        return false;
    }

    // 第二步：初始化 RKNN 模型
    // 即使在 host 端（无 NPU）也会返回 true，只是推理功能不可用。
    if (!init_rknn()) {
        std::cerr << "RKNN init failed (OK on host — NPU not available)\n";
        rknn_available_ = false;
    } else {
        rknn_available_ = true;
    }

    return true;
}

bool Detector::load_labels(const std::string& path)
{
    std::ifstream file(path);
    if (!file) {
        std::cerr << "cannot open labels file: " << path << '\n';
        return false;
    }

    labels_.clear();
    std::string line;
    while (std::getline(file, line)) {
        // 去掉 Windows 风格的 \r 换行符
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) labels_.push_back(line);
    }
    return !labels_.empty();
}

// ============================================================================
// RKNN 模型初始化（板端最关键的一步）
// ============================================================================
//
// 这个函数做了几件关键事情：
//
//  1. 从文件加载 .rknn 模型，创建 NPU 推理 context
//  2. 查询模型元信息：输入/输出格式、维度、量化参数
//  3. 查询 native（物理）输出格式（RV1106 可能用 NC1HWC2）
//  4. 将所有信息保存到成员变量中，供推理阶段使用
//
// NC1HWC2 格式解释（RV1106 特有）：
//   标准格式 NCHW: [batch=1, channels=144, height=2100, width=1]
//   NC1HWC2 格式: [batch=1, C1=9, height=2100, width=1, C2=16]
//   C1*C2 = 9*16 = 144 = 总通道数
//   每个 C2 块内 16 个连续通道是紧密排列的（便于 NPU 的 SIMD 计算）
//
bool Detector::init_rknn()
{
#ifdef USE_RKNN
    std::cout << "model: " << config_.path << '\n';
    std::cout << "input size: " << config_.input_width << "x" << config_.input_height << '\n';

    // ---- 打印模型文件指纹，方便调试时确认版本 ----
    const FileFingerprint fp = fingerprint_file(config_.path);
    if (fp.ok) {
        std::cout << "model fingerprint: size=" << fp.size
                  << " fnv1a=0x" << std::hex << fp.fnv1a << std::dec << '\n';
    } else {
        std::cout << "model fingerprint: unavailable\n";
    }

    // ---- 1. 创建 RKNN context ----
    // 这是 NPU 推理的核心句柄，所有后续操作都通过它进行。
    // 参数: ctx指针, 模型文件路径, 最大输入数(0=默认), 最大输出数(0=默认), 标志(0=默认)
    rknn_context ctx = 0;
    int ret = rknn_init(&ctx, const_cast<char*>(config_.path.c_str()), 0, 0, nullptr);
    if (ret != 0) {
        std::cerr << "rknn_init failed: " << ret << '\n';
        return false;
    }
    // 将整数 context 转为 void* 存储（避免头文件依赖）
    rknn_ctx_ = reinterpret_cast<void*>(static_cast<uintptr_t>(ctx));

    // ---- 2. 查询 SDK 和驱动版本 ----
    rknn_sdk_version ver;
    ret = rknn_query(ctx, RKNN_QUERY_SDK_VERSION, &ver, sizeof(ver));
    if (ret == 0) {
        std::cout << "RKNN SDK: " << ver.api_version << " / driver " << ver.drv_version << '\n';
    }

    // ---- 3. 查询输入输出张量的数量 ----
    // n_input:  输入张量数（YOLO 通常为 1）
    // n_output: 输出张量数（可能是 1 或 6，取决于模型导出方式）
    rknn_input_output_num io_num;
    ret = rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    if (ret != 0) {
        std::cerr << "rknn_query IN_OUT_NUM failed: " << ret << '\n';
        return false;
    }
    std::cout << "inputs: " << io_num.n_input << "  outputs: " << io_num.n_output << '\n';

    // ---- 4. 查询输入张量属性 ----
    // 获取模型期望的：尺寸、数据格式、量化参数等
    rknn_tensor_attr input_attr;
    memset(&input_attr, 0, sizeof(input_attr));
    input_attr.index = 0;
    ret = rknn_query(ctx, RKNN_QUERY_INPUT_ATTR, &input_attr, sizeof(input_attr));
    if (ret != 0) {
        std::cerr << "rknn_query INPUT_ATTR failed: " << ret << '\n';
        return false;
    }

    if (input_attr.n_dims < 4) {
        std::cerr << "unexpected input dims: " << input_attr.n_dims << '\n';
        return false;
    }

    // 保存输入属性
    model_input_format_ = input_attr.fmt;
    model_input_type_ = input_attr.type;
    model_input_zp_ = input_attr.zp;
    model_input_scale_ = input_attr.scale;
    model_input_size_ = input_attr.size;
    model_input_size_with_stride_ = input_attr.size_with_stride;

    // 从 dims 中提取 H 和 W（根据数据格式不同，位置也不同）
    // NHWC: [batch=1, H, W, C=3]  → H=dims[1], W=dims[2]
    // NCHW: [batch=1, C=3, H, W]  → H=dims[2], W=dims[3]
    if (input_attr.fmt == RKNN_TENSOR_NHWC) {
        model_input_h_ = static_cast<int>(input_attr.dims[1]);
        model_input_w_ = static_cast<int>(input_attr.dims[2]);
    } else if (input_attr.fmt == RKNN_TENSOR_NCHW) {
        model_input_h_ = static_cast<int>(input_attr.dims[2]);
        model_input_w_ = static_cast<int>(input_attr.dims[3]);
    } else {
        std::cerr << "unsupported input format: " << get_format_string(input_attr.fmt) << '\n';
        return false;
    }

    std::cout << "model expects: "
              << model_input_w_ << "x" << model_input_h_
              << " fmt=" << get_format_string(input_attr.fmt)
              << " type=" << get_type_string(input_attr.type)
              << " qnt=" << get_qnt_type_string(input_attr.qnt_type)
              << " zp=" << input_attr.zp
              << " scale=" << input_attr.scale
              << " size=" << input_attr.size
              << " stride_size=" << input_attr.size_with_stride << '\n';

    // 确保模型输入是 INT8（当前 RV1106 只支持 INT8 量化模型）
    if (input_attr.type != RKNN_TENSOR_INT8) {
        std::cerr << "unsupported input type: " << get_type_string(input_attr.type) << '\n';
        return false;
    }

    // ---- 5. 查询 native（物理）输入属性 ----
    // 逻辑格式是 NHWC/NCHW，但 NPU 内部可能有不同排列。
    // 以物理格式为准保存原始 attr，set_io_mem 时直接复用。
    memset(&native_input_attr_, 0, sizeof(native_input_attr_));
    native_input_attr_.index = 0;
    ret = rknn_query(ctx, RKNN_QUERY_NATIVE_INPUT_ATTR, &native_input_attr_, sizeof(native_input_attr_));
    if (ret == 0) {
        std::cout << "native input: fmt=" << get_format_string(native_input_attr_.fmt)
                  << " type=" << get_type_string(native_input_attr_.type)
                  << " size=" << native_input_attr_.size
                  << " stride_size=" << native_input_attr_.size_with_stride
                  << " dims=[";
        for (uint32_t i = 0; i < native_input_attr_.n_dims; ++i) {
            if (i > 0) std::cout << ", ";
            std::cout << native_input_attr_.dims[i];
        }
        std::cout << "]\n";
    }

    // ---- 6. 查询输出张量属性 ----
    // 这是最关键的部分：确定输出是 1 个融合头还是 6 个原始头，
    // 以及每个输出的格式（可能是 NC1HWC2 物理格式）。
    if (io_num.n_output < 1) {
        std::cerr << "no output tensors\n";
        return false;
    }
    model_output_count_ = static_cast<int>(io_num.n_output);

    output_tensors_.clear();
    for (uint32_t output_index = 0; output_index < io_num.n_output; ++output_index) {
        rknn_tensor_attr output_attr;
        memset(&output_attr, 0, sizeof(output_attr));
        output_attr.index = output_index;
        ret = rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &output_attr, sizeof(output_attr));
        if (ret != 0) {
            std::cerr << "rknn_query OUTPUT_ATTR failed: " << ret << '\n';
            return false;
        }

        std::cout << "output[" << output_index << "]: " << output_attr.n_elems << " elems, "
                  << output_attr.size << " bytes"
                  << " fmt=" << get_format_string(output_attr.fmt)
                  << " type=" << get_type_string(output_attr.type)
                  << " qnt=" << get_qnt_type_string(output_attr.qnt_type)
                  << " zp=" << output_attr.zp
                  << " scale=" << output_attr.scale
                  << " dims=[";
        for (uint32_t i = 0; i < output_attr.n_dims; ++i) {
            if (i > 0) std::cout << ", ";
            std::cout << output_attr.dims[i];
        }
        std::cout << "]\n";

        // ---- 解析输出的逻辑维度 ----
        OutputTensorInfo info;
        info.format = output_attr.fmt;
        info.type = output_attr.type;
        info.zero_point = output_attr.zp;
        info.scale = output_attr.scale;
        info.size = output_attr.size;
        info.size_with_stride = output_attr.size_with_stride;

        // 根据格式和维度数提取 C/H/W
        if (output_attr.n_dims >= 4 && output_attr.fmt == RKNN_TENSOR_NHWC) {
            // NHWC: [1, H, W, C]
            info.height = static_cast<int>(output_attr.dims[1]);
            info.width = static_cast<int>(output_attr.dims[2]);
            info.channels = static_cast<int>(output_attr.dims[3]);
        } else if (output_attr.n_dims >= 4) {
            // NCHW 或未知格式: [1, C, H, W]
            info.channels = static_cast<int>(output_attr.dims[1]);
            info.height = static_cast<int>(output_attr.dims[2]);
            info.width = static_cast<int>(output_attr.dims[3]);
        } else if (output_attr.n_dims >= 3) {
            // 3 维: [1, C, N]
            info.channels = static_cast<int>(output_attr.dims[1]);
            info.height = static_cast<int>(output_attr.dims[2]);
            info.width = 1;
        }

        // ---- 查询 native（物理）输出属性 ----
        // RV1106 NPU 可能以 NC1HWC2 格式输出，需要记录物理格式用于反量化
        rknn_tensor_attr native_output_attr;
        memset(&native_output_attr, 0, sizeof(native_output_attr));
        native_output_attr.index = output_index;
        ret = rknn_query(ctx, RKNN_QUERY_NATIVE_OUTPUT_ATTR, &native_output_attr, sizeof(native_output_attr));
        if (ret == 0) {
            std::cout << "native output[" << output_index << "]: "
                      << "fmt=" << get_format_string(native_output_attr.fmt)
                      << " type=" << get_type_string(native_output_attr.type)
                      << " qnt=" << get_qnt_type_string(native_output_attr.qnt_type)
                      << " zp=" << native_output_attr.zp
                      << " scale=" << native_output_attr.scale
                      << " size=" << native_output_attr.size
                      << " stride_size=" << native_output_attr.size_with_stride
                      << " dims=[";
            for (uint32_t i = 0; i < native_output_attr.n_dims; ++i) {
                if (i > 0) std::cout << ", ";
                std::cout << native_output_attr.dims[i];
            }
            std::cout << "]\n";

            // 保存原始 native attr（set_io_mem 时直接复用，仅修改 size_with_stride）
            info.native_attr = native_output_attr;

            // 物理格式优先于逻辑格式（反量化必须按物理格式来）
            info.storage_format = native_output_attr.fmt;
            info.storage_type = native_output_attr.type;
            if (native_output_attr.scale > 0.0f) {
                info.storage_zero_point = native_output_attr.zp;
                info.storage_scale = native_output_attr.scale;
            }
            info.storage_size = native_output_attr.size;
            info.storage_size_with_stride = native_output_attr.size_with_stride;

            // 解析 NC1HWC2 的 5 维结构
            if (native_output_attr.fmt == RKNN_TENSOR_NC1HWC2 && native_output_attr.n_dims >= 5) {
                info.storage_c1 = static_cast<int>(native_output_attr.dims[1]);
                info.storage_height = static_cast<int>(native_output_attr.dims[2]);
                info.storage_width = static_cast<int>(native_output_attr.dims[3]);
                info.storage_c2 = static_cast<int>(native_output_attr.dims[4]);
            } else {
                info.storage_format = output_attr.fmt;
            }
        } else {
            // 如果没有 native 信息，物理格式 = 逻辑格式，用 output_attr 作为 fallback
            info.native_attr = output_attr;
            info.storage_format = output_attr.fmt;
            info.storage_type = output_attr.type;
            info.storage_zero_point = output_attr.zp;
            info.storage_scale = output_attr.scale;
            info.storage_size = output_attr.size;
            info.storage_size_with_stride = output_attr.size_with_stride;
        }
        output_tensors_.push_back(info);
    }

    // 输出张量数量决定后处理路径：
    //   6 个输出 → postprocess_raw_heads（每个尺度各 2 个输出：框特征 + 类别分数）
    //   1 个输出 → postprocess（融合后的输出）
    if (output_tensors_.size() == 1) {
        model_output_channels_ = output_tensors_[0].channels;
        model_output_n_pred_ = output_tensors_[0].height;
        std::cout << "decoded output layout: " << model_output_channels_ << " channels, "
                  << model_output_n_pred_ << " predictions\n";
    } else {
        std::cout << "raw head outputs: " << output_tensors_.size() << '\n';
    }

    return true;
#else
    // ---- Host 端（无 NPU）的占位实现 ----
    std::cout << "model path: " << config_.path << '\n';
    std::cout << "labels path: " << config_.labels << '\n';
    std::cout << "input size: " << config_.input_width << "x" << config_.input_height << '\n';
    std::cout << "RKNN not compiled in (host build)" << '\n';
    return false;
#endif
}

// ============================================================================
// 图像预处理
// ============================================================================

// ---- Letterbox 缩放：等比缩放 + 灰色填充 ----
//
// YOLO 模型要求固定尺寸输入（当前 person/fire/smoke 模型为 320x320），但输入图片比例各异。
// 直接拉伸会变形，影响检测精度。所以使用 letterbox：
//   1. 按比例缩放，使长边 = 目标尺寸
//   2. 用灰色 (rgb=114) 填充短边两侧
//
// 示例：413x579 的图 → 等比缩放 → 灰边填充 → 模型输入尺寸
//
// 返回值 info 记录了缩放比例和填充量，后处理时需要用来反算原图坐标。
//
uint8_t* Detector::resize_letterbox(const uint8_t* src, int src_w, int src_h,
                                     int target_w, int target_h,
                                     LetterboxInfo& info)
{
    // 计算缩放比例（取长边方向的比例，确保图像完全放入目标区域）
    float scale = std::min(static_cast<float>(target_w) / src_w,
                           static_cast<float>(target_h) / src_h);
    int new_w = static_cast<int>(std::round(src_w * scale));
    int new_h = static_cast<int>(std::round(src_h * scale));

    const int c = 3;  // RGB 三通道

    // 临时缓冲区：缩放后的实际图像（无填充）
    auto* resized = new uint8_t[new_w * new_h * c];
    for (int ch = 0; ch < c; ++ch) {
        resize_channel(src, src_w, src_h, resized, new_w, new_h, c, ch);
    }

    // 目标缓冲区：填充灰色 (114)，然后贴入缩放后的图像
    const uint8_t gray = 114;  // YOLO 标准的灰色填充值
    const int total = target_w * target_h * c;
    auto* out = new uint8_t[total];

    int pad_left = (target_w - new_w) / 2;  // 左右等分
    int pad_top  = (target_h - new_h) / 2;  // 上下等分

    // 全填灰色
    for (int i = 0; i < total; ++i) out[i] = gray;

    // 把缩放后的图像贴到灰色背景正中央
    for (int y = 0; y < new_h; ++y) {
        const uint8_t* src_row = resized + y * new_w * c;
        uint8_t*       dst_row = out + ((pad_top + y) * target_w + pad_left) * c;
        std::memcpy(dst_row, src_row, static_cast<size_t>(new_w) * c);
    }

    delete[] resized;

    // 保存 letterbox 参数，后处理时用于坐标反算
    info.scale = scale;
    info.pad_left = pad_left;
    info.pad_top = pad_top;
    return out;
}

// ---- 批量量化：把整张 uint8 图片转为 int8 张量 ----
//
// NHWC → NCHW 转换：如果模型要求 NCHW，需要把交错排列 (R1G1B1R2G2B2...)
// 重新排列为平面排列 (R平面 G平面 B平面)
//
int8_t* Detector::quantize_input_int8(const uint8_t* hwc_data, int w, int h)
{
    const int total = w * h * 3;
    auto* out = new int8_t[total];
    const int plane = w * h;  // 单个颜色平面的像素数

    if (model_input_format_ == RKNN_TENSOR_NCHW) {
        // HWC → CHW：逐行逐列转换为平面排列
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const int hwc_idx = (y * w + x) * 3;
                out[0 * plane + y * w + x] = quantize_u8_to_i8(hwc_data[hwc_idx + 0], model_input_scale_, model_input_zp_);
                out[1 * plane + y * w + x] = quantize_u8_to_i8(hwc_data[hwc_idx + 1], model_input_scale_, model_input_zp_);
                out[2 * plane + y * w + x] = quantize_u8_to_i8(hwc_data[hwc_idx + 2], model_input_scale_, model_input_zp_);
            }
        }
        return out;
    }

    // NHWC：保持交错排列，直接逐像素量化
    for (int i = 0; i < total; ++i) {
        out[i] = quantize_u8_to_i8(hwc_data[i], model_input_scale_, model_input_zp_);
    }
    return out;
}

// ============================================================================
// RKNN 推理主流程（板端）
// ============================================================================
//
// 本函数完成完整的推理流水线：
//   预处理(letterbox+量化) → rknn_set_io_mem → rknn_run → rknn_mem_sync → NC1HWC2反量化 → 后处理
//
// 使用 rknn_set_io_mem 零拷贝 API（RV1106 上唯一可行的路径）。
// 关键：set_io_mem 的 attr 必须直接复用 rknn_query 返回的原生属性，不能手动重建。
//   rknn_inputs_set / rknn_outputs_get 在 RV1106 上均不支持。
//
std::vector<Detection> Detector::run_rknn_on_rgb(const uint8_t* rgb_data, int img_w, int img_h)
{
#ifdef USE_RKNN
    rknn_context ctx = static_cast<rknn_context>(reinterpret_cast<uintptr_t>(rknn_ctx_));
    if (ctx == 0) return {};

    // ---- 1. letterbox 缩放 ----
    LetterboxInfo lb;
    uint8_t* letterboxed = resize_letterbox(rgb_data, img_w, img_h,
                                             model_input_w_, model_input_h_, lb);

    // ---- 2. uint8 → int8 量化 ----
    int8_t* input_buf = quantize_input_int8(letterboxed, model_input_w_, model_input_h_);
    delete[] letterboxed;

    // ---- 3. 创建输入内存并注册到 NPU（零拷贝，使用 native attr） ----
    const uint32_t input_size = static_cast<uint32_t>(model_input_w_ * model_input_h_ * 3);
    const uint32_t input_alloc = model_input_size_with_stride_ > input_size
        ? model_input_size_with_stride_ : input_size;

    rknn_tensor_mem* input_mem = rknn_create_mem(ctx, input_alloc);
    if (!input_mem || !input_mem->virt_addr) {
        std::cerr << "rknn_create_mem failed for input\n";
        delete[] input_buf;
        return {};
    }
    memset(input_mem->virt_addr, 0, input_mem->size);
    memcpy(input_mem->virt_addr, input_buf, input_size);
    delete[] input_buf;

    // 直接使用 query 返回的 native input 属性
    rknn_tensor_attr input_io_attr = native_input_attr_;
    if (input_io_attr.size_with_stride < input_io_attr.size) {
        input_io_attr.size_with_stride = input_io_attr.size;
    }

    int ret = rknn_set_io_mem(ctx, input_mem, &input_io_attr);
    if (ret < 0) {
        std::cerr << "rknn_set_io_mem input (native attr) failed: " << ret << '\n';
        rknn_destroy_mem(ctx, input_mem);
        return {};
    }

    // ---- 4. 创建输出内存（直接复用 query 返回的 native 属性） ----
    std::vector<rknn_tensor_mem*> output_mems;
    output_mems.reserve(output_tensors_.size());

    for (size_t i = 0; i < output_tensors_.size(); ++i) {
        const OutputTensorInfo& info = output_tensors_[i];
        const uint32_t buf_size = info.storage_size_with_stride > info.storage_size
            ? info.storage_size_with_stride : info.storage_size;

        rknn_tensor_mem* mem = rknn_create_mem(ctx, buf_size);
        if (!mem || !mem->virt_addr) {
            std::cerr << "rknn_create_mem failed for output[" << i << "]\n";
            for (auto* m : output_mems) rknn_destroy_mem(ctx, m);
            rknn_destroy_mem(ctx, input_mem);
            return {};
        }
        memset(mem->virt_addr, 0, mem->size);

        // 直接使用 query 返回的 native 属性，不修改任何字段
        rknn_tensor_attr attr = info.native_attr;
        if (attr.size_with_stride < attr.size) {
            attr.size_with_stride = attr.size;
        }

        ret = rknn_set_io_mem(ctx, mem, &attr);
        if (ret < 0) {
            std::cerr << "rknn_set_io_mem output[" << i << "] failed: " << ret << '\n';
            rknn_destroy_mem(ctx, mem);
            for (auto* m : output_mems) rknn_destroy_mem(ctx, m);
            rknn_destroy_mem(ctx, input_mem);
            return {};
        }
        output_mems.push_back(mem);
    }

    // ---- 5. 执行 NPU 推理 ----
#ifdef __arm__
    rknn_mem_sync(ctx, input_mem, RKNN_MEM_SYNC_TO_DEVICE);
#endif

    ret = rknn_run(ctx, nullptr);
    if (ret < 0) {
        std::cerr << "rknn_run failed: " << ret << '\n';
        for (auto* m : output_mems) rknn_destroy_mem(ctx, m);
        rknn_destroy_mem(ctx, input_mem);
        return {};
    }

#ifdef __arm__
    for (size_t i = 0; i < output_mems.size(); ++i) {
        rknn_mem_sync(ctx, output_mems[i], RKNN_MEM_SYNC_FROM_DEVICE);
    }
#endif

    // ---- 6. 反量化：NC1HWC2 INT8 → NCHW float ----
    // NPU 输出的原始数据在 NC1HWC2 格式中，需要逐元素转换到 NCHW。
    std::vector<Detection> results;
    std::vector<std::vector<float>> dequant_outputs;
    dequant_outputs.reserve(output_mems.size());

    for (size_t i = 0; i < output_mems.size(); ++i) {
        const OutputTensorInfo& info = output_tensors_[i];
        const size_t elem_count = static_cast<size_t>(info.channels) * info.height * info.width;
        std::vector<float> values(elem_count, 0.0f);

        const auto* src = static_cast<const int8_t*>(output_mems[i]->virt_addr);

        if (info.storage_format == RKNN_TENSOR_NC1HWC2 && info.storage_c2 > 0) {
            // NC1HWC2 → NCHW 转换 + 反量化
            const int c1 = info.storage_c1;       // 通道块数（如 80ch → c1=5, c2=16）
            const int storage_h = info.storage_height;
            const int storage_w = info.storage_width;
            const int c2 = info.storage_c2;       // 每个块内的通道数
            const int storage_channels = c1 * c2; // 含 NC1HWC2 对齐填充的物理通道数
            const int logical_channels = std::min(info.channels, storage_channels);
            const int logical_h = std::min(info.height, storage_h);
            const int logical_w = std::min(info.width, storage_w);
            const int zp = info.storage_scale > 0.0f ? info.storage_zero_point : info.zero_point;
            const float scale = info.storage_scale > 0.0f ? info.storage_scale : info.scale;

            for (int c = 0; c < logical_channels; ++c) {
                const int c1_idx = c / c2;        // C1 索引（0~4）
                const int c2_idx = c % c2;        // C2 索引（0~15）
                for (int y = 0; y < logical_h; ++y) {
                    for (int x = 0; x < logical_w; ++x) {
                        // NC1HWC2 源偏移: [c1][y][x][c2]
                        const size_t src_idx = (static_cast<size_t>(c1_idx) * storage_h * storage_w * c2)
                                             + (static_cast<size_t>(y) * storage_w * c2)
                                             + (static_cast<size_t>(x) * c2)
                                             + c2_idx;
                        // NCHW 目标偏移: [c][y][x]
                        const size_t dst_idx = (static_cast<size_t>(c) * info.height + y) * info.width + x;
                        values[dst_idx] = (static_cast<int>(src[src_idx]) - zp) * scale;
                    }
                }
            }
        } else {
            // 非 NC1HWC2：按逻辑格式直接反量化
            for (size_t j = 0; j < elem_count; ++j) {
                values[j] = (static_cast<int>(src[j]) - info.zero_point) * info.scale;
            }
        }
        dequant_outputs.push_back(std::move(values));
    }

    // 释放输出内存
    for (auto* m : output_mems) rknn_destroy_mem(ctx, m);

    // ---- 7. 根据输出数量选择后处理路径 ----
    if (dequant_outputs.size() == 6) {
        std::vector<const float*> output_ptrs;
        output_ptrs.reserve(dequant_outputs.size());
        for (const auto& output : dequant_outputs) {
            output_ptrs.push_back(output.data());
        }
        results = postprocess_raw_heads(output_ptrs, img_w, img_h, lb);
    } else if (dequant_outputs.size() == 1) {
        results = postprocess(dequant_outputs[0].data(), img_w, img_h, lb);
    } else {
        std::cerr << "unsupported output count: " << dequant_outputs.size() << '\n';
    }

    rknn_destroy_mem(ctx, input_mem);
    return results;
#else
    (void)rgb_data; (void)img_w; (void)img_h;
    return {};
#endif
}

// ---- 轻量推理接口 ----
bool Detector::run_inference(const uint8_t* rgb_data, int img_w, int img_h)
{
#ifdef USE_RKNN
    return !run_rknn_on_rgb(rgb_data, img_w, img_h).empty();
#else
    (void)rgb_data; (void)img_w; (void)img_h;
    return false;
#endif
}

// ---- 从原始输出张量中按 (channel, y, x) 取出一个 float 值 ----
// 根据张量的逻辑格式（NCHW 或 NHWC）计算正确的内存偏移。
float Detector::raw_output_at(const float* output, const OutputTensorInfo& info,
                              int channel, int y, int x) const
{
    if (info.format == RKNN_TENSOR_NHWC) {
        // NHWC: output[(y * W + x) * C + channel]
        return output[(y * info.width + x) * info.channels + channel];
    }
    // NCHW: output[(channel * H + y) * W + x]
    return output[(channel * info.height + y) * info.width + x];
}

// ============================================================================
// 后处理路径 1：6 个原始输出头（推荐路径，DFL 在 C++ 端计算）
// ============================================================================
//
// YOLOv8 的检测头在 3 个尺度上预测：
//   P3 (stride=8)
//   P4 (stride=16)
//   P5 (stride=32)
//
// 每个尺度输出 2 个张量：
//   box[i]：边界框特征，通道数 = reg_max × 4 = 16 × 4 = 64
//           64 个值被分成 4 组（左、上、右、下），每组 16 个 bin
//   cls[i]：类别分数（logit），通道数 = 模型类别数
//
// DFL（Distribution Focal Loss）解码：
//   边界框的每一边（left, top, right, bottom）用 16 个 bin 表示。
//   每个 bin 代表该边在 anchor 点的偏移量（0~15 像素，在特征图尺度）。
//   对这 16 个值做 softmax，然后用加权和得到最终的偏移量：
//
//     offset = Σ(softmax(bin_i) × i)   for i = 0 .. 15
//
//   softmax 实现使用了 max-logit 减法技巧以避免数值溢出：
//     softmax(x_i) = exp(x_i - max_x) / Σ exp(x_j - max_x)
//     offset = Σ(softmax(x_i) × i)
//
// 类别顺序（由 models/labels/security_labels.txt 定义）：
//   0 = fire, 1 = smoke, 2 = person
// 对应 ONNX metadata names = {0: 'fire', 1: 'smoke', 2: 'person'}
// 后处理动态读取 cls_info.channels 个类别，不做硬编码假设。
//
std::vector<Detection> Detector::postprocess_raw_heads(const std::vector<const float*>& outputs,
                                                       int orig_w, int orig_h,
                                                       const LetterboxInfo& lb)
{
    if (outputs.size() != 6 || output_tensors_.size() != 6) {
        std::cerr << "raw head output count mismatch\n";
        return {};
    }

    // YOLOv8 三个检测尺度对应的下采样倍率
    const int strides[3] = {8, 16, 32};
    std::vector<Box> candidates;
    static int raw_head_debug_reports = 0;
    const bool log_raw_head_stats = raw_head_debug_reports < 6;

    // ---- 遍历三个尺度 ----
    for (int scale_index = 0; scale_index < 3; ++scale_index) {
        const int box_index = scale_index * 2;      // 框特征在输出数组中的偶数位置
        const int cls_index = box_index + 1;         // 类别分数在输出数组中的奇数位置
        const OutputTensorInfo& box_info = output_tensors_[box_index];
        const OutputTensorInfo& cls_info = output_tensors_[cls_index];
        const float* box_output = outputs[box_index];
        const float* cls_output = outputs[cls_index];

        if (!box_output || !cls_output) continue;

        if (box_info.channels != kYolov8RegMax * 4 || cls_info.channels <= 0) {
            std::cerr << "unexpected raw head shape at scale " << scale_index << '\n';
            continue;
        }

        const int grid_h = box_info.height;
        const int grid_w = box_info.width;
        const int stride = strides[scale_index];
        std::vector<float> class_logit_max(static_cast<size_t>(cls_info.channels),
                                           -std::numeric_limits<float>::infinity());
        std::vector<float> class_score_max(static_cast<size_t>(cls_info.channels), 0.0f);
        std::vector<double> class_score_sum(static_cast<size_t>(cls_info.channels), 0.0);
        std::vector<int> class_score_ge_025(static_cast<size_t>(cls_info.channels), 0);
        std::vector<int> class_score_ge_threshold(static_cast<size_t>(cls_info.channels), 0);
        std::vector<int> class_best_count(static_cast<size_t>(cls_info.channels), 0);
        int neutral_best_scores = 0;
        int scale_candidates = 0;

        // ---- 遍历该尺度的每个网格位置 ----
        for (int y = 0; y < grid_h; ++y) {
            for (int x = 0; x < grid_w; ++x) {

                int best_class_id = 0;
                float class0_logit = raw_output_at(cls_output, cls_info, 0, y, x);
                float best_score = sigmoid(class0_logit);
                class_logit_max[0] = std::max(class_logit_max[0], class0_logit);
                class_score_max[0] = std::max(class_score_max[0], best_score);
                class_score_sum[0] += best_score;
                if (best_score >= 0.25f) {
                    ++class_score_ge_025[0];
                }
                if (best_score >= config_.score_threshold) {
                    ++class_score_ge_threshold[0];
                }
                for (int class_id = 1; class_id < cls_info.channels; ++class_id) {
                    const float logit = raw_output_at(cls_output, cls_info, class_id, y, x);
                    const float score = sigmoid(logit);
                    class_logit_max[static_cast<size_t>(class_id)] =
                        std::max(class_logit_max[static_cast<size_t>(class_id)], logit);
                    class_score_max[static_cast<size_t>(class_id)] =
                        std::max(class_score_max[static_cast<size_t>(class_id)], score);
                    class_score_sum[static_cast<size_t>(class_id)] += score;
                    if (score >= 0.25f) {
                        ++class_score_ge_025[static_cast<size_t>(class_id)];
                    }
                    if (score >= config_.score_threshold) {
                        ++class_score_ge_threshold[static_cast<size_t>(class_id)];
                    }
                    if (score > best_score) {
                        best_score = score;
                        best_class_id = class_id;
                    }
                }
                ++class_best_count[static_cast<size_t>(best_class_id)];

                if (best_score <= 0.5f + kNeutralScoreEpsilon) {
                    ++neutral_best_scores;
                    continue;
                }
                if (best_score < config_.score_threshold) continue;

                // ---- DFL 解码：把 64 个框特征变成 4 个边界距离 ----
                //   64 通道 = 4 边 × 16 bin，每边独立做 softmax + 加权和
                float dist[4] = {0.f, 0.f, 0.f, 0.f};  // left, top, right, bottom

                for (int side = 0; side < 4; ++side) {
                    // 第一步：找该边的 16 个 logit 中的最大值
                    // 用于 softmax 的数值稳定技巧（exp(x - max) 避免溢出）
                    float max_logit = raw_output_at(box_output, box_info, side * kYolov8RegMax, y, x);
                    for (int bin = 1; bin < kYolov8RegMax; ++bin) {
                        max_logit = std::max(max_logit,
                            raw_output_at(box_output, box_info, side * kYolov8RegMax + bin, y, x));
                    }

                    // 第二步：softmax + 加权和
                    // softmax(x_i) = exp(x_i - max) / Σ exp(x_j - max)
                    // weighted = Σ softmax(x_i) * i
                    float sum_exp = 0.0f;
                    float weighted = 0.0f;
                    for (int bin = 0; bin < kYolov8RegMax; ++bin) {
                        const float value = std::exp(
                            raw_output_at(box_output, box_info, side * kYolov8RegMax + bin, y, x) - max_logit);
                        sum_exp += value;
                        weighted += value * static_cast<float>(bin);
                    }
                    // 加权平均 = 期望偏移量（在特征图网格尺度下，单位：像素）
                    dist[side] = sum_exp > 0.0f ? weighted / sum_exp : 0.0f;
                }

                // ---- 坐标解码：把 anchor 点 + DFL 偏移 → 边界框坐标 ----
                // YOLOv8 的 anchor 点是网格单元中心（如 (x+0.5, y+0.5)）
                //   左上角 = (anchor_x - left_dist,  anchor_y - top_dist)
                //   右下角 = (anchor_x + right_dist, anchor_y + bottom_dist)
                // 然后乘以 stride 从特征图尺度映射到输入图尺度
                const float anchor_x = static_cast<float>(x) + 0.5f;
                const float anchor_y = static_cast<float>(y) + 0.5f;
                float x1 = (anchor_x - dist[0]) * stride;
                float y1 = (anchor_y - dist[1]) * stride;
                float x2 = (anchor_x + dist[2]) * stride;
                float y2 = (anchor_y + dist[3]) * stride;

                // ---- 坐标映射：letterbox 空间 → 原图空间 ----
                // 步骤：去填充 → 去缩放
                //   原图坐标 = (输入图坐标 - pad) / scale
                x1 = (x1 - lb.pad_left) / lb.scale;
                y1 = (y1 - lb.pad_top) / lb.scale;
                x2 = (x2 - lb.pad_left) / lb.scale;
                y2 = (y2 - lb.pad_top) / lb.scale;

                // 裁剪到原图有效范围
                x1 = clamp(x1, 0.f, static_cast<float>(orig_w) - 1.f);
                y1 = clamp(y1, 0.f, static_cast<float>(orig_h) - 1.f);
                x2 = clamp(x2, 0.f, static_cast<float>(orig_w) - 1.f);
                y2 = clamp(y2, 0.f, static_cast<float>(orig_h) - 1.f);

                // 丢弃无效框（面积为零或负数）
                if (x2 <= x1 || y2 <= y1) continue;
                const std::string label = label_for_class(labels_, best_class_id);
                if (label == "person" && is_implausible_person_box(x1, y1, x2, y2, orig_w, orig_h)) {
                    continue;
                }

                candidates.push_back({x1, y1, x2, y2, best_score, best_class_id});
                ++scale_candidates;
            }
        }

        // ---- raw head 诊断日志（仅前 6 次推理打印） ----
        //
        // 指标说明（用于排查 fire/smoke/person 检出问题）：
        //
        //   neutral_best  : 最高类分数 ≤ 0.5 的网格数（全为背景则 = 总网格数）
        //   candidates    : 通过初步筛选后进入 DFL 解码的候选框数
        //   *_logit_max   : 该类在该尺度下的最大 logit
        //   *_score_max   : 该类最大 sigmoid(logit)，0.5=logit=0 决策边界
        //   *_score_mean  : 该类在所有网格的平均 sigmoid 分数
        //   *_score_ge_025: 该类分数 > 0.25 的网格数
        //   *_score_ge_threshold: 该类分数 > config_.score_threshold 的网格数
        //   *_best_count  : 该类成为该网格最佳类别的次数
        //
        // 注意：ONNX 对原始训练图产生正 logit（如 fire=0.743），
        // 但经过 SC3336 ISP 管道（AWB/CCM/降噪）后的画面可能使 logit 全部转负。
        // 详见 PROJECT_LOG.md 2026-06-09 "ISP 管道导致 fire/smoke 检测失效"。
        // ==================================================================
        if (log_raw_head_stats) {
            const std::streamsize old_precision = std::cout.precision();
            const std::ios::fmtflags old_flags = std::cout.flags();
            const int grid_points = grid_h * grid_w;
            std::cout << std::fixed << std::setprecision(6);
            std::cout << "raw head scale " << scale_index
                      << " stride=" << stride
                      << " neutral_best=" << neutral_best_scores
                      << " candidates=" << scale_candidates;
            for (int class_id = 0; class_id < cls_info.channels; ++class_id) {
                const double score_mean = grid_points > 0
                    ? class_score_sum[static_cast<size_t>(class_id)] / grid_points
                    : 0.0;
                std::cout << " " << label_for_class(labels_, class_id)
                          << "_logit_max=" << class_logit_max[static_cast<size_t>(class_id)]
                          << " " << label_for_class(labels_, class_id)
                          << "_score_max=" << class_score_max[static_cast<size_t>(class_id)]
                          << " " << label_for_class(labels_, class_id)
                          << "_score_mean=" << score_mean
                          << " " << label_for_class(labels_, class_id)
                          << "_score_ge_025=" << class_score_ge_025[static_cast<size_t>(class_id)]
                          << " " << label_for_class(labels_, class_id)
                          << "_score_ge_threshold=" << class_score_ge_threshold[static_cast<size_t>(class_id)]
                          << " " << label_for_class(labels_, class_id)
                          << "_best_count=" << class_best_count[static_cast<size_t>(class_id)];
            }
            std::cout << '\n';
            std::cout.precision(old_precision);
            std::cout.flags(old_flags);
        }
    }
    if (log_raw_head_stats) {
        ++raw_head_debug_reports;
    }

    // ---- NMS：合并所有尺度的候选框，去除重叠框 ----
    auto kept = nms(candidates, config_.nms_threshold);

    std::vector<Detection> result;
    for (const auto& box : kept) {
        Detection det;
        det.label = label_for_class(labels_, box.class_id);
        det.score = box.score;
        det.x = static_cast<int>(box.x1);
        det.y = static_cast<int>(box.y1);
        det.width = static_cast<int>(box.x2 - box.x1);
        det.height = static_cast<int>(box.y2 - box.y1);
        result.push_back(det);
    }
    return result;
}

// ============================================================================
// 后处理路径 2：单个融合输出（DFL 已在 ONNX 中完成）
// ============================================================================
//
// 此路径适用于 DFL 已在模型导出时融合进 ONNX 的情况。
// 输出格式：[1, C, N, 1] 其中 C = 4 (bbox) + 类别数
// bbox 的 4 个值已经是归一化的坐标（cx, cy, w, h 在 0~1 之间）。
//
std::vector<Detection> Detector::postprocess(const float* output,
                                              int orig_w, int orig_h,
                                              const LetterboxInfo& lb)
{
    if (!output) return {};

    const int pred_channels = model_output_channels_;
    const int num_pred = model_output_n_pred_;

    if (pred_channels < 5 || num_pred < 1) {
        std::cerr << "invalid output layout: " << pred_channels
                  << " ch x " << num_pred << " pred\n";
        return {};
    }

    const int num_classes_out = pred_channels - 4;  // 前 4 个是 bbox 坐标

    std::cout << "output: " << pred_channels << " channels, "
              << num_pred << " predictions, "
              << num_classes_out << " classes (labels file has "
              << labels_.size() << ")\n";

    std::vector<Box> candidates;

    // 遍历所有预测（2100 个）
    for (int i = 0; i < num_pred; ++i) {
        // 输出内存布局：[1][C][P][1]，NCHW 排列，行优先
        // 通道 c 的第 i 个值地址 = c * num_pred + i

        // 边界框坐标（已归一化到 0~1）
        float cx = output[0 * num_pred + i];  // 中心 x（归一化）
        float cy = output[1 * num_pred + i];  // 中心 y（归一化）
        float bw = output[2 * num_pred + i];  // 宽度（归一化）
        float bh = output[3 * num_pred + i];  // 高度（归一化）

        int best_class_id = 0;
        float best_score = output[4 * num_pred + i];
        for (int class_id = 1; class_id < num_classes_out; ++class_id) {
            const float score = output[(4 + class_id) * num_pred + i];
            if (score > best_score) {
                best_score = score;
                best_class_id = class_id;
            }
        }
        if (best_score < config_.score_threshold)
            continue;

        // 归一化坐标 (cx,cy,w,h) → 像素坐标 (x1,y1,x2,y2)
        float x1 = (cx - bw * 0.5f);
        float y1 = (cy - bh * 0.5f);
        float x2 = (cx + bw * 0.5f);
        float y2 = (cy + bh * 0.5f);

        // 坐标反算：归一化坐标 → letterbox 像素 → 原图像素
        //   步骤 1：归一化坐标 × 模型输入尺寸 = letterbox 中的像素坐标
        //   步骤 2：(像素坐标 - pad) / scale = 原图像素坐标
        x1 = (x1 * model_input_w_ - lb.pad_left) / lb.scale;
        y1 = (y1 * model_input_h_ - lb.pad_top) / lb.scale;
        x2 = (x2 * model_input_w_ - lb.pad_left) / lb.scale;
        y2 = (y2 * model_input_h_ - lb.pad_top) / lb.scale;

        // 裁剪到原图有效范围
        x1 = clamp(x1, 0.f, static_cast<float>(orig_w) - 1.f);
        y1 = clamp(y1, 0.f, static_cast<float>(orig_h) - 1.f);
        x2 = clamp(x2, 0.f, static_cast<float>(orig_w) - 1.f);
        y2 = clamp(y2, 0.f, static_cast<float>(orig_h) - 1.f);

        if (x2 <= x1 || y2 <= y1) continue;
        const std::string label = label_for_class(labels_, best_class_id);
        if (label == "person" && is_implausible_person_box(x1, y1, x2, y2, orig_w, orig_h)) {
            continue;
        }

        candidates.push_back({x1, y1, x2, y2, best_score, best_class_id});
    }

    // NMS 去重
    auto kept = nms(candidates, config_.nms_threshold);

    std::vector<Detection> result;
    for (const auto& box : kept) {
        Detection det;
        det.score = box.score;
        det.x = static_cast<int>(box.x1);
        det.y = static_cast<int>(box.y1);
        det.width  = static_cast<int>(box.x2 - box.x1);
        det.height = static_cast<int>(box.y2 - box.y1);

        det.label = label_for_class(labels_, box.class_id);
        result.push_back(det);
    }

    return result;
}

// ============================================================================
// NMS（非极大值抑制）：去除重叠的检测框
// ============================================================================
//
// 为什么要 NMS？
//   模型可能对同一个目标产生多个高度重叠的检测框。
//   NMS 保留分数最高的框，抑制与它重叠过高的其他框。
//
// 算法流程：
//   1. 按置信度从高到低排序
//   2. 取最高分框作为保留框
//   3. 移除所有与保留框 IoU > threshold 的同类框
//   4. 重复直到所有框处理完毕
//

// ---- IoU（交并比）：衡量两个框的重叠程度 ----
// 公式：IoU = 交集面积 / 并集面积
// 取值范围 0~1，1 表示完全重叠，0 表示不相交
float Detector::iou(const Box& a, const Box& b)
{
    // 交集矩形 = 两个矩形的重叠区域
    float ix1 = std::max(a.x1, b.x1);
    float iy1 = std::max(a.y1, b.y1);
    float ix2 = std::min(a.x2, b.x2);
    float iy2 = std::min(a.y2, b.y2);

    float iw = std::max(0.f, ix2 - ix1);  // 交集宽度（可能为 0）
    float ih = std::max(0.f, iy2 - iy1);  // 交集高度（可能为 0）
    float inter = iw * ih;                 // 交集面积

    float area_a = (a.x2 - a.x1) * (a.y2 - a.y1);  // A 的面积
    float area_b = (b.x2 - b.x1) * (b.y2 - b.y1);  // B 的面积
    float denom = area_a + area_b - inter;            // 并集面积 = A + B - 交集

    return denom > 0.f ? inter / denom : 0.f;
}

std::vector<Box> Detector::nms(const std::vector<Box>& boxes, float threshold)
{
    // 按分数降序排列（最高分在前）
    std::vector<Box> sorted = boxes;
    std::sort(sorted.begin(), sorted.end(),
              [](const Box& a, const Box& b) { return a.score > b.score; });

    std::vector<bool> suppressed(sorted.size(), false);
    std::vector<Box> result;

    for (size_t i = 0; i < sorted.size(); ++i) {
        if (suppressed[i]) continue;
        result.push_back(sorted[i]);  // 当前最高分框保留

        // 检查后面的框是否与当前保留框高度重叠
        for (size_t j = i + 1; j < sorted.size(); ++j) {
            if (suppressed[j]) continue;
            // 只抑制同类别框（不同类别的框即使重叠也保留）
            if (sorted[i].class_id != sorted[j].class_id) continue;
            if (iou(sorted[i], sorted[j]) > threshold) {
                suppressed[j] = true;
            }
        }
    }
    return result;
}

// ============================================================================
// 公开接口：对图片文件执行检测
// ============================================================================
//
// 使用方式：
//   auto detections = detector.detect_image("test.jpg");
//   for (auto& det : detections) {
//       std::cout << det.label << ": " << det.score << " @ ("
//                 << det.x << "," << det.y << ")\n";
//   }
//
std::vector<Detection> Detector::detect_image(const std::string& image_path)
{
    std::cout << "detect image: " << image_path << '\n';

    if (!rknn_available_) {
        std::cout << "RKNN inference is not connected yet\n";
        return {};
    }

    // 用 stb_image 加载图片（header-only 库，无需 OpenCV 等重依赖）
    // 参数: 文件路径, &宽, &高, &通道数, 强制通道数(3=RGB)
    int w = 0, h = 0, channels = 0;
    unsigned char* data = stbi_load(image_path.c_str(), &w, &h, &channels, 3);
    if (!data) {
        std::cerr << "failed to load image: " << image_path << '\n';
        return {};
    }
    std::cout << "loaded " << w << "x" << h << " RGB\n";

    std::vector<Detection> results = detect_rgb(data, w, h);
    stbi_image_free(data);
    return results;
}

std::vector<Detection> Detector::detect_rgb(const uint8_t* rgb_data, int img_w, int img_h)
{
    if (!rknn_available_) {
        std::cout << "RKNN inference is not connected yet\n";
        return {};
    }

    if (!rgb_data || img_w <= 0 || img_h <= 0) {
        std::cerr << "invalid RGB frame\n";
        return {};
    }

    return run_rknn_on_rgb(rgb_data, img_w, img_h);
}
