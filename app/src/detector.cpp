#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "detector.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <utility>

#include <rknn_api.h>

// ---------------------------------------------------------------------------
// 辅助函数
// ---------------------------------------------------------------------------

namespace {

constexpr int kCocoPersonClassId = 0;
constexpr int kYolov8RegMax = 16;

float clamp(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

float sigmoid(float value)
{
    return 1.0f / (1.0f + std::exp(-value));
}

int8_t quantize_u8_to_i8(uint8_t value, float scale, int zero_point)
{
    if (scale <= 0.0f) {
        return static_cast<int8_t>(static_cast<int>(value) - 128);
    }

    const float normalized = static_cast<float>(value) / 255.0f;
    const int quantized = static_cast<int>(std::round(normalized / scale)) + zero_point;
    const int clipped = std::max(-128, std::min(127, quantized));
    return static_cast<int8_t>(clipped);
}

void print_input_stats(const uint8_t* image, const int8_t* quantized, int w, int h)
{
    const int total = w * h * 3;
    int min_u8 = 255;
    int max_u8 = 0;
    int min_i8 = 127;
    int max_i8 = -128;
    long long sum_u8 = 0;
    long long sum_i8 = 0;

    for (int i = 0; i < total; ++i) {
        const int u8_value = image[i];
        const int i8_value = quantized[i];
        min_u8 = std::min(min_u8, u8_value);
        max_u8 = std::max(max_u8, u8_value);
        min_i8 = std::min(min_i8, i8_value);
        max_i8 = std::max(max_i8, i8_value);
        sum_u8 += u8_value;
        sum_i8 += i8_value;
    }

    const double inv_total = total > 0 ? 1.0 / static_cast<double>(total) : 0.0;
    const int center = ((h / 2) * w + (w / 2)) * 3;
    std::cout << "input stats: u8[min=" << min_u8
              << ", max=" << max_u8
              << ", mean=" << sum_u8 * inv_total
              << "] int8[min=" << min_i8
              << ", max=" << max_i8
              << ", mean=" << sum_i8 * inv_total
              << "] center_rgb=("
              << static_cast<int>(image[center + 0]) << ","
              << static_cast<int>(image[center + 1]) << ","
              << static_cast<int>(image[center + 2]) << ")\n";
}

// 单通道双线性插值缩放
void resize_channel(const uint8_t* src, int src_w, int src_h,
                    uint8_t* dst, int dst_w, int dst_h, int channel, int c)
{
    const float scale_x = static_cast<float>(src_w) / dst_w;
    const float scale_y = static_cast<float>(src_h) / dst_h;

    for (int dy = 0; dy < dst_h; ++dy) {
        float sy = dy * scale_y;
        int sy0 = static_cast<int>(sy);
        int sy1 = std::min(sy0 + 1, src_h - 1);
        float fy = sy - sy0;

        for (int dx = 0; dx < dst_w; ++dx) {
            float sx = dx * scale_x;
            int sx0 = static_cast<int>(sx);
            int sx1 = std::min(sx0 + 1, src_w - 1);
            float fx = sx - sx0;

            float a = src[(sy0 * src_w + sx0) * channel + c] * (1.f - fx)
                    + src[(sy0 * src_w + sx1) * channel + c] * fx;
            float b = src[(sy1 * src_w + sx0) * channel + c] * (1.f - fx)
                    + src[(sy1 * src_w + sx1) * channel + c] * fx;

            dst[(dy * dst_w + dx) * channel + c] = static_cast<uint8_t>(a * (1.f - fy) + b * fy);
        }
    }
}

} // 命名空间结束

// ---------------------------------------------------------------------------
// 检测器
// ---------------------------------------------------------------------------

Detector::Detector(ModelConfig config)
    : config_(std::move(config))
{
}

Detector::~Detector()
{
#ifdef USE_RKNN
    if (rknn_ctx_) {
        rknn_destroy(reinterpret_cast<uintptr_t>(rknn_ctx_));
    }
#endif
}

bool Detector::initialize()
{
    if (!load_labels(config_.labels)) {
        std::cerr << "failed to load labels: " << config_.labels << '\n';
        return false;
    }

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
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) labels_.push_back(line);
    }
    return !labels_.empty();
}

// ---------------------------------------------------------------------------
// RKNN 初始化
// ---------------------------------------------------------------------------

bool Detector::init_rknn()
{
#ifdef USE_RKNN
    std::cout << "model: " << config_.path << '\n';
    std::cout << "input size: " << config_.input_width << "x" << config_.input_height << '\n';

    // 从文件加载 RKNN 模型
    rknn_context ctx = 0;
    int ret = rknn_init(&ctx, const_cast<char*>(config_.path.c_str()), 0, 0, nullptr);
    if (ret != 0) {
        std::cerr << "rknn_init failed: " << ret << '\n';
        return false;
    }
    rknn_ctx_ = reinterpret_cast<void*>(static_cast<uintptr_t>(ctx));

    // 查询 SDK 版本
    rknn_sdk_version ver;
    ret = rknn_query(ctx, RKNN_QUERY_SDK_VERSION, &ver, sizeof(ver));
    if (ret == 0) {
        std::cout << "RKNN SDK: " << ver.api_version << " / driver " << ver.drv_version << '\n';
    }

    // 查询输入输出数量
    rknn_input_output_num io_num;
    ret = rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    if (ret != 0) {
        std::cerr << "rknn_query IN_OUT_NUM failed: " << ret << '\n';
        return false;
    }
    std::cout << "inputs: " << io_num.n_input << "  outputs: " << io_num.n_output << '\n';

    // 查询输入属性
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

    model_input_format_ = input_attr.fmt;
    model_input_type_ = input_attr.type;
    model_input_zp_ = input_attr.zp;
    model_input_scale_ = input_attr.scale;
    model_input_size_ = input_attr.size;
    model_input_size_with_stride_ = input_attr.size_with_stride;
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

    if (input_attr.type != RKNN_TENSOR_INT8) {
        std::cerr << "unsupported input type: " << get_type_string(input_attr.type) << '\n';
        return false;
    }

    rknn_tensor_attr native_input_attr;
    memset(&native_input_attr, 0, sizeof(native_input_attr));
    native_input_attr.index = 0;
    ret = rknn_query(ctx, RKNN_QUERY_NATIVE_INPUT_ATTR, &native_input_attr, sizeof(native_input_attr));
    if (ret == 0) {
        std::cout << "native input: fmt=" << get_format_string(native_input_attr.fmt)
                  << " type=" << get_type_string(native_input_attr.type)
                  << " size=" << native_input_attr.size
                  << " stride_size=" << native_input_attr.size_with_stride
                  << " dims=[";
        for (uint32_t i = 0; i < native_input_attr.n_dims; ++i) {
            if (i > 0) std::cout << ", ";
            std::cout << native_input_attr.dims[i];
        }
        std::cout << "]\n";
    } else {
        std::cout << "native input query skipped: " << ret << '\n';
    }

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

        OutputTensorInfo info;
        info.format = output_attr.fmt;
        info.type = output_attr.type;
        info.zero_point = output_attr.zp;
        info.scale = output_attr.scale;
        info.size = output_attr.size;
        info.size_with_stride = output_attr.size_with_stride;
        info.storage_format = output_attr.fmt;
        info.storage_type = output_attr.type;
        info.storage_zero_point = output_attr.zp;
        info.storage_scale = output_attr.scale;
        info.storage_size = output_attr.size;
        info.storage_size_with_stride = output_attr.size_with_stride;
        if (output_attr.n_dims >= 4 && output_attr.fmt == RKNN_TENSOR_NHWC) {
            info.height = static_cast<int>(output_attr.dims[1]);
            info.width = static_cast<int>(output_attr.dims[2]);
            info.channels = static_cast<int>(output_attr.dims[3]);
        } else if (output_attr.n_dims >= 4) {
            info.channels = static_cast<int>(output_attr.dims[1]);
            info.height = static_cast<int>(output_attr.dims[2]);
            info.width = static_cast<int>(output_attr.dims[3]);
        } else if (output_attr.n_dims >= 3) {
            info.channels = static_cast<int>(output_attr.dims[1]);
            info.height = static_cast<int>(output_attr.dims[2]);
            info.width = 1;
        }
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

            info.storage_format = native_output_attr.fmt;
            info.storage_type = native_output_attr.type;
            if (native_output_attr.scale > 0.0f) {
                info.storage_zero_point = native_output_attr.zp;
                info.storage_scale = native_output_attr.scale;
            }
            info.storage_size = native_output_attr.size;
            info.storage_size_with_stride = native_output_attr.size_with_stride;
            if (native_output_attr.fmt == RKNN_TENSOR_NC1HWC2 && native_output_attr.n_dims >= 5) {
                info.storage_c1 = static_cast<int>(native_output_attr.dims[1]);
                info.storage_height = static_cast<int>(native_output_attr.dims[2]);
                info.storage_width = static_cast<int>(native_output_attr.dims[3]);
                info.storage_c2 = static_cast<int>(native_output_attr.dims[4]);
            }
        }
        output_tensors_.push_back(info);
    }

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
    std::cout << "model path: " << config_.path << '\n';
    std::cout << "labels path: " << config_.labels << '\n';
    std::cout << "input size: " << config_.input_width << "x" << config_.input_height << '\n';
    std::cout << "RKNN not compiled in (host build)" << '\n';
    return false;
#endif
}

// ---------------------------------------------------------------------------
// 预处理
// ---------------------------------------------------------------------------

uint8_t* Detector::resize_letterbox(const uint8_t* src, int src_w, int src_h,
                                     int target_w, int target_h,
                                     LetterboxInfo& info)
{
    // 等比缩放
    float scale = std::min(static_cast<float>(target_w) / src_w,
                           static_cast<float>(target_h) / src_h);
    int new_w = static_cast<int>(std::round(src_w * scale));
    int new_h = static_cast<int>(std::round(src_h * scale));

    const int c = 3;
    // 临时缓冲区：缩放后的图像（不含 padding）
    auto* resized = new uint8_t[new_w * new_h * c];
    for (int ch = 0; ch < c; ++ch) {
        resize_channel(src, src_w, src_h, resized, new_w, new_h, c, ch);
    }

    // 目标缓冲区，灰色填充
    const uint8_t gray = 114;
    const int total = target_w * target_h * c;
    auto* out = new uint8_t[total];

    int pad_left = (target_w - new_w) / 2;
    int pad_top  = (target_h - new_h) / 2;

    for (int i = 0; i < total; ++i) out[i] = gray;

    // 粘贴缩放后的图像
    for (int y = 0; y < new_h; ++y) {
        const uint8_t* src_row = resized + y * new_w * c;
        uint8_t*       dst_row = out + ((pad_top + y) * target_w + pad_left) * c;
        std::memcpy(dst_row, src_row, static_cast<size_t>(new_w) * c);
    }

    delete[] resized;

    info.scale = scale;
    info.pad_left = pad_left;
    info.pad_top = pad_top;
    return out;
}

int8_t* Detector::quantize_input_int8(const uint8_t* hwc_data, int w, int h)
{
    const int total = w * h * 3;
    auto* out = new int8_t[total];
    const int plane = w * h;

    if (model_input_format_ == RKNN_TENSOR_NCHW) {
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

    for (int i = 0; i < total; ++i) {
        out[i] = quantize_u8_to_i8(hwc_data[i], model_input_scale_, model_input_zp_);
    }
    return out;
}

std::vector<Detection> Detector::run_rknn_on_rgb(const uint8_t* rgb_data, int img_w, int img_h)
{
#ifdef USE_RKNN
    rknn_context ctx = static_cast<rknn_context>(reinterpret_cast<uintptr_t>(rknn_ctx_));
    if (ctx == 0) return {};

    // 缩放到模型输入尺寸，并保留原图比例。
    LetterboxInfo lb;
    uint8_t* letterboxed = resize_letterbox(rgb_data, img_w, img_h,
                                             model_input_w_, model_input_h_, lb);

    // RV1106 当前运行库不接受 UINT8 自动转换，先手动量化成模型需要的 INT8 张量。
    int8_t* input_buf = quantize_input_int8(letterboxed, model_input_w_, model_input_h_);
    print_input_stats(letterboxed, input_buf, model_input_w_, model_input_h_);
    delete[] letterboxed;

    const uint32_t tensor_size = model_input_size_ > 0
        ? model_input_size_
        : static_cast<uint32_t>(model_input_w_ * model_input_h_ * 3);
    const uint32_t alloc_size = model_input_size_with_stride_ > tensor_size
        ? model_input_size_with_stride_
        : tensor_size;

    rknn_tensor_mem* input_mem = rknn_create_mem(ctx, alloc_size);
    if (!input_mem || !input_mem->virt_addr) {
        std::cerr << "rknn_create_mem failed for input size: " << alloc_size << '\n';
        delete[] input_buf;
        return {};
    }

    memset(input_mem->virt_addr, 0, input_mem->size);
    memcpy(input_mem->virt_addr, input_buf, tensor_size);
    delete[] input_buf;

    rknn_tensor_attr input_mem_attr;
    memset(&input_mem_attr, 0, sizeof(input_mem_attr));
    input_mem_attr.index = 0;
    input_mem_attr.n_dims = 4;
    if (model_input_format_ == RKNN_TENSOR_NHWC) {
        input_mem_attr.dims[0] = 1;
        input_mem_attr.dims[1] = static_cast<uint32_t>(model_input_h_);
        input_mem_attr.dims[2] = static_cast<uint32_t>(model_input_w_);
        input_mem_attr.dims[3] = 3;
    } else {
        input_mem_attr.dims[0] = 1;
        input_mem_attr.dims[1] = 3;
        input_mem_attr.dims[2] = static_cast<uint32_t>(model_input_h_);
        input_mem_attr.dims[3] = static_cast<uint32_t>(model_input_w_);
    }
    input_mem_attr.n_elems = static_cast<uint32_t>(model_input_w_ * model_input_h_ * 3);
    input_mem_attr.size = tensor_size;
    input_mem_attr.size_with_stride = alloc_size;
    input_mem_attr.fmt = static_cast<rknn_tensor_format>(model_input_format_);
    input_mem_attr.type = static_cast<rknn_tensor_type>(model_input_type_);
    input_mem_attr.qnt_type = RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC;
    input_mem_attr.zp = model_input_zp_;
    input_mem_attr.scale = model_input_scale_;
    input_mem_attr.pass_through = 1;

    int ret = rknn_set_io_mem(ctx, input_mem, &input_mem_attr);
    if (ret < 0) {
        std::cerr << "rknn_set_io_mem input failed with pass_through=1: " << ret << '\n';
        input_mem_attr.pass_through = 0;
        ret = rknn_set_io_mem(ctx, input_mem, &input_mem_attr);
    }
    if (ret < 0) {
        std::cerr << "rknn_set_io_mem input failed: " << ret << '\n';
        rknn_destroy_mem(ctx, input_mem);
        return {};
    }

    std::vector<rknn_tensor_mem*> output_mems;
    output_mems.reserve(output_tensors_.size());
    for (size_t i = 0; i < output_tensors_.size(); ++i) {
        const OutputTensorInfo& info = output_tensors_[i];
        const uint32_t output_tensor_size = info.storage_size > 0 ? info.storage_size : info.size;
        const uint32_t output_size = info.storage_size_with_stride > output_tensor_size
            ? info.storage_size_with_stride
            : output_tensor_size;
        rknn_tensor_mem* output_mem = rknn_create_mem(ctx, output_size);
        if (!output_mem || !output_mem->virt_addr) {
            std::cerr << "rknn_create_mem failed for output[" << i << "] size: " << output_size << '\n';
            for (auto* mem : output_mems) rknn_destroy_mem(ctx, mem);
            rknn_destroy_mem(ctx, input_mem);
            return {};
        }
        memset(output_mem->virt_addr, 0, output_mem->size);

        rknn_tensor_attr output_mem_attr;
        memset(&output_mem_attr, 0, sizeof(output_mem_attr));
        output_mem_attr.index = static_cast<uint32_t>(i);
        if (info.storage_format == RKNN_TENSOR_NC1HWC2) {
            output_mem_attr.n_dims = 5;
            output_mem_attr.dims[0] = 1;
            output_mem_attr.dims[1] = static_cast<uint32_t>(info.storage_c1);
            output_mem_attr.dims[2] = static_cast<uint32_t>(info.storage_height > 0 ? info.storage_height : info.height);
            output_mem_attr.dims[3] = static_cast<uint32_t>(info.storage_width > 0 ? info.storage_width : info.width);
            output_mem_attr.dims[4] = static_cast<uint32_t>(info.storage_c2);
        } else if (info.storage_format == RKNN_TENSOR_NHWC) {
            output_mem_attr.n_dims = 4;
            output_mem_attr.dims[0] = 1;
            output_mem_attr.dims[1] = static_cast<uint32_t>(info.height);
            output_mem_attr.dims[2] = static_cast<uint32_t>(info.width);
            output_mem_attr.dims[3] = static_cast<uint32_t>(info.channels);
        } else {
            output_mem_attr.n_dims = 4;
            output_mem_attr.dims[0] = 1;
            output_mem_attr.dims[1] = static_cast<uint32_t>(info.channels);
            output_mem_attr.dims[2] = static_cast<uint32_t>(info.height);
            output_mem_attr.dims[3] = static_cast<uint32_t>(info.width);
        }
        output_mem_attr.n_elems = static_cast<uint32_t>(info.channels * info.height * info.width);
        output_mem_attr.size = output_tensor_size;
        output_mem_attr.size_with_stride = output_size;
        output_mem_attr.fmt = static_cast<rknn_tensor_format>(info.storage_format);
        output_mem_attr.type = static_cast<rknn_tensor_type>(info.storage_type);
        output_mem_attr.qnt_type = RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC;
        output_mem_attr.zp = info.storage_zero_point;
        output_mem_attr.scale = info.storage_scale;
        output_mem_attr.pass_through = 1;

        ret = rknn_set_io_mem(ctx, output_mem, &output_mem_attr);
        if (ret < 0) {
            std::cerr << "rknn_set_io_mem output[" << i << "] failed with pass_through=1: " << ret << '\n';
            output_mem_attr.pass_through = 0;
            ret = rknn_set_io_mem(ctx, output_mem, &output_mem_attr);
        }
        if (ret < 0) {
            std::cerr << "rknn_set_io_mem output[" << i << "] failed: " << ret << '\n';
            rknn_destroy_mem(ctx, output_mem);
            for (auto* mem : output_mems) rknn_destroy_mem(ctx, mem);
            rknn_destroy_mem(ctx, input_mem);
            return {};
        }

        output_mems.push_back(output_mem);
    }

    ret = rknn_run(ctx, nullptr);
    if (ret < 0) {
        std::cerr << "rknn_run failed: " << ret << '\n';
        for (auto* mem : output_mems) rknn_destroy_mem(ctx, mem);
        rknn_destroy_mem(ctx, input_mem);
        return {};
    }

    std::vector<Detection> results;
    std::vector<std::vector<float>> dequant_outputs;
    dequant_outputs.reserve(output_mems.size());
    for (size_t i = 0; i < output_mems.size(); ++i) {
        const OutputTensorInfo& info = output_tensors_[i];
        const size_t elem_count = static_cast<size_t>(info.channels) * info.height * info.width;
        std::vector<float> values(elem_count);
        if (info.storage_type == RKNN_TENSOR_INT8) {
            const auto* src = static_cast<const int8_t*>(output_mems[i]->virt_addr);
            if (info.storage_format == RKNN_TENSOR_NC1HWC2) {
                const int storage_h = info.storage_height > 0 ? info.storage_height : info.height;
                const int storage_w = info.storage_width > 0 ? info.storage_width : info.width;
                const int storage_c2 = info.storage_c2 > 0 ? info.storage_c2 : 16;
                for (int c = 0; c < info.channels; ++c) {
                    const int c1 = c / storage_c2;
                    const int c2 = c % storage_c2;
                    for (int y = 0; y < info.height; ++y) {
                        for (int x = 0; x < info.width; ++x) {
                            // RKNN native 输出按 NC1HWC2 排列，需要还原为后处理使用的 NCHW。
                            const size_t src_index = (((static_cast<size_t>(c1) * storage_h + y) * storage_w + x) * storage_c2 + c2);
                            const size_t dst_index = (static_cast<size_t>(c) * info.height + y) * info.width + x;
                            values[dst_index] = (static_cast<int>(src[src_index]) - info.storage_zero_point) * info.storage_scale;
                        }
                    }
                }
            } else {
                for (size_t j = 0; j < elem_count; ++j) {
                    values[j] = (static_cast<int>(src[j]) - info.storage_zero_point) * info.storage_scale;
                }
            }
        } else if (info.storage_type == RKNN_TENSOR_UINT8) {
            const auto* src = static_cast<const uint8_t*>(output_mems[i]->virt_addr);
            for (size_t j = 0; j < elem_count; ++j) {
                values[j] = (static_cast<int>(src[j]) - info.storage_zero_point) * info.storage_scale;
            }
        } else {
            const auto* src = static_cast<const float*>(output_mems[i]->virt_addr);
            memcpy(values.data(), src, elem_count * sizeof(float));
        }
        dequant_outputs.push_back(std::move(values));
    }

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

    for (auto* mem : output_mems) rknn_destroy_mem(ctx, mem);
    rknn_destroy_mem(ctx, input_mem);
    return results;
#else
    (void)rgb_data; (void)img_w; (void)img_h;
    return {};
#endif
}

bool Detector::run_inference(const uint8_t* rgb_data, int img_w, int img_h)
{
#ifdef USE_RKNN
    return !run_rknn_on_rgb(rgb_data, img_w, img_h).empty();
#else
    (void)rgb_data; (void)img_w; (void)img_h;
    return false;
#endif
}

float Detector::raw_output_at(const float* output, const OutputTensorInfo& info,
                              int channel, int y, int x) const
{
    if (info.format == RKNN_TENSOR_NHWC) {
        return output[(y * info.width + x) * info.channels + channel];
    }
    return output[(channel * info.height + y) * info.width + x];
}

std::vector<Detection> Detector::postprocess_raw_heads(const std::vector<const float*>& outputs,
                                                       int orig_w, int orig_h,
                                                       const LetterboxInfo& lb)
{
    if (outputs.size() != 6 || output_tensors_.size() != 6) {
        std::cerr << "raw head output count mismatch\n";
        return {};
    }

    const int strides[3] = {8, 16, 32};
    std::vector<Box> candidates;
    int total_raw_candidates = 0;

    for (int scale_index = 0; scale_index < 3; ++scale_index) {
        const int box_index = scale_index * 2;
        const int cls_index = box_index + 1;
        const OutputTensorInfo& box_info = output_tensors_[box_index];
        const OutputTensorInfo& cls_info = output_tensors_[cls_index];
        const float* box_output = outputs[box_index];
        const float* cls_output = outputs[cls_index];

        if (!box_output || !cls_output) continue;
        if (box_info.channels != kYolov8RegMax * 4 || cls_info.channels <= kCocoPersonClassId) {
            std::cerr << "unexpected raw head shape at scale " << scale_index << '\n';
            continue;
        }

        const int grid_h = box_info.height;
        const int grid_w = box_info.width;
        const int stride = strides[scale_index];
        float max_person_logit = -1.0e30f;
        float max_person_score = 0.0f;
        int scale_candidates = 0;

        for (int y = 0; y < grid_h; ++y) {
            for (int x = 0; x < grid_w; ++x) {
                const float person_logit = raw_output_at(cls_output, cls_info, kCocoPersonClassId, y, x);
                const float score = sigmoid(person_logit);
                if (person_logit > max_person_logit) max_person_logit = person_logit;
                if (score > max_person_score) max_person_score = score;
                if (score < config_.score_threshold) continue;
                ++scale_candidates;
                ++total_raw_candidates;

                float dist[4] = {0.f, 0.f, 0.f, 0.f};
                for (int side = 0; side < 4; ++side) {
                    float max_logit = raw_output_at(box_output, box_info, side * kYolov8RegMax, y, x);
                    for (int bin = 1; bin < kYolov8RegMax; ++bin) {
                        max_logit = std::max(max_logit, raw_output_at(box_output, box_info, side * kYolov8RegMax + bin, y, x));
                    }

                    float sum_exp = 0.0f;
                    float weighted = 0.0f;
                    for (int bin = 0; bin < kYolov8RegMax; ++bin) {
                        const float value = std::exp(raw_output_at(box_output, box_info, side * kYolov8RegMax + bin, y, x) - max_logit);
                        sum_exp += value;
                        weighted += value * static_cast<float>(bin);
                    }
                    dist[side] = sum_exp > 0.0f ? weighted / sum_exp : 0.0f;
                }

                const float anchor_x = static_cast<float>(x) + 0.5f;
                const float anchor_y = static_cast<float>(y) + 0.5f;
                float x1 = (anchor_x - dist[0]) * stride;
                float y1 = (anchor_y - dist[1]) * stride;
                float x2 = (anchor_x + dist[2]) * stride;
                float y2 = (anchor_y + dist[3]) * stride;

                x1 = (x1 - lb.pad_left) / lb.scale;
                y1 = (y1 - lb.pad_top) / lb.scale;
                x2 = (x2 - lb.pad_left) / lb.scale;
                y2 = (y2 - lb.pad_top) / lb.scale;

                x1 = clamp(x1, 0.f, static_cast<float>(orig_w) - 1.f);
                y1 = clamp(y1, 0.f, static_cast<float>(orig_h) - 1.f);
                x2 = clamp(x2, 0.f, static_cast<float>(orig_w) - 1.f);
                y2 = clamp(y2, 0.f, static_cast<float>(orig_h) - 1.f);
                if (x2 <= x1 || y2 <= y1) continue;

                candidates.push_back({x1, y1, x2, y2, score, kCocoPersonClassId});
            }
        }

        std::cout << "raw head scale " << scale_index
                  << " stride=" << stride
                  << " person_logit_max=" << max_person_logit
                  << " person_score_max=" << max_person_score
                  << " candidates=" << scale_candidates << '\n';
    }

    auto kept = nms(candidates, config_.nms_threshold);
    std::cout << "raw head candidates total=" << total_raw_candidates
              << " after_nms=" << kept.size() << '\n';
    std::vector<Detection> result;
    for (const auto& box : kept) {
        Detection det;
        det.label = labels_.empty() ? "person" : labels_[0];
        det.score = box.score;
        det.x = static_cast<int>(box.x1);
        det.y = static_cast<int>(box.y1);
        det.width = static_cast<int>(box.x2 - box.x1);
        det.height = static_cast<int>(box.y2 - box.y1);
        result.push_back(det);
    }
    return result;
}

// ---------------------------------------------------------------------------
// 后处理
// ---------------------------------------------------------------------------

std::vector<Detection> Detector::postprocess(const float* output,
                                              int orig_w, int orig_h,
                                              const LetterboxInfo& lb)
{
    if (!output) return {};

    // 输出布局从 rknn_query OUTPUT_ATTR 直接获取，不做猜测。
    const int pred_channels = model_output_channels_;
    const int num_pred = model_output_n_pred_;

    if (pred_channels < 5 || num_pred < 1) {
        std::cerr << "invalid output layout: " << pred_channels
                  << " ch x " << num_pred << " pred\n";
        return {};
    }

    const int num_classes_out = pred_channels - 4;

    std::cout << "output: " << pred_channels << " channels, "
              << num_pred << " predictions, "
              << num_classes_out << " classes (labels file has "
              << labels_.size() << ")\n";

    std::vector<Box> candidates;

    for (int i = 0; i < num_pred; ++i) {
        // 输出内存布局: [1][C][P][1]，行优先
        // 偏移量计算：通道索引 * 预测框数量 + 预测框索引

        float cx = output[0 * num_pred + i];
        float cy = output[1 * num_pred + i];
        float bw = output[2 * num_pred + i];
        float bh = output[3 * num_pred + i];

        if (kCocoPersonClassId >= num_classes_out) {
            std::cerr << "person class is not present in model output\n";
            break;
        }

        // 当前模型是 COCO YOLOv8n，本阶段只做 person 检测。
        // 只读取 class 0，避免把 COCO 其他类别误映射成 security_labels.txt 里的 fire。
        const float best_score = output[(4 + kCocoPersonClassId) * num_pred + i];
        if (best_score < config_.score_threshold)
            continue;
        const int best_class = kCocoPersonClassId;

        // 坐标已归一化到 [0..1]（ONNX fix 阶段做的 bbox normalize）
        float x1 = (cx - bw * 0.5f);
        float y1 = (cy - bh * 0.5f);
        float x2 = (cx + bw * 0.5f);
        float y2 = (cy + bh * 0.5f);

        // 归一化坐标 → 原图坐标
        // 填充后图像像素：px = x_norm * model_input_w
        // 原图像素：(px - pad_left) / scale
        x1 = (x1 * model_input_w_ - lb.pad_left) / lb.scale;
        y1 = (y1 * model_input_h_ - lb.pad_top) / lb.scale;
        x2 = (x2 * model_input_w_ - lb.pad_left) / lb.scale;
        y2 = (y2 * model_input_h_ - lb.pad_top) / lb.scale;

        // 裁剪到原图范围内
        x1 = clamp(x1, 0.f, static_cast<float>(orig_w) - 1.f);
        y1 = clamp(y1, 0.f, static_cast<float>(orig_h) - 1.f);
        x2 = clamp(x2, 0.f, static_cast<float>(orig_w) - 1.f);
        y2 = clamp(y2, 0.f, static_cast<float>(orig_h) - 1.f);

        // 丢弃退化的框
        if (x2 <= x1 || y2 <= y1) continue;

        candidates.push_back({x1, y1, x2, y2, best_score, best_class});
    }

    // 非极大值抑制
    auto kept = nms(candidates, config_.nms_threshold);

    // 转为 Detection 结构体（class_id → label 名称）
    std::vector<Detection> result;
    for (const auto& box : kept) {
        Detection det;
        det.score = box.score;
        det.x = static_cast<int>(box.x1);
        det.y = static_cast<int>(box.y1);
        det.width  = static_cast<int>(box.x2 - box.x1);
        det.height = static_cast<int>(box.y2 - box.y1);

        if (box.class_id == kCocoPersonClassId && !labels_.empty()) {
            det.label = labels_[box.class_id];
        } else {
            det.label = "person";
        }
        result.push_back(det);
    }

    return result;
}

float Detector::iou(const Box& a, const Box& b)
{
    float ix1 = std::max(a.x1, b.x1);
    float iy1 = std::max(a.y1, b.y1);
    float ix2 = std::min(a.x2, b.x2);
    float iy2 = std::min(a.y2, b.y2);

    float iw = std::max(0.f, ix2 - ix1);
    float ih = std::max(0.f, iy2 - iy1);
    float inter = iw * ih;

    float area_a = (a.x2 - a.x1) * (a.y2 - a.y1);
    float area_b = (b.x2 - b.x1) * (b.y2 - b.y1);
    float denom = area_a + area_b - inter;
    return denom > 0.f ? inter / denom : 0.f;
}

std::vector<Box> Detector::nms(const std::vector<Box>& boxes, float threshold)
{
    std::vector<Box> sorted = boxes;
    std::sort(sorted.begin(), sorted.end(),
              [](const Box& a, const Box& b) { return a.score > b.score; });

    std::vector<bool> suppressed(sorted.size(), false);
    std::vector<Box> result;

    for (size_t i = 0; i < sorted.size(); ++i) {
        if (suppressed[i]) continue;
        result.push_back(sorted[i]);
        for (size_t j = i + 1; j < sorted.size(); ++j) {
            if (suppressed[j]) continue;
            if (sorted[i].class_id != sorted[j].class_id) continue;
            if (iou(sorted[i], sorted[j]) > threshold) {
                suppressed[j] = true;
            }
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// 公开接口
// ---------------------------------------------------------------------------

std::vector<Detection> Detector::detect_image(const std::string& image_path)
{
    std::cout << "detect image: " << image_path << '\n';

    if (!rknn_available_) {
        std::cout << "RKNN inference is not connected yet\n";
        return {};
    }

    // 用 stb_image 加载图片
    int w = 0, h = 0, channels = 0;
    unsigned char* data = stbi_load(image_path.c_str(), &w, &h, &channels, 3);  // 强制 RGB
    if (!data) {
        std::cerr << "failed to load image: " << image_path << '\n';
        return {};
    }
    std::cout << "loaded " << w << "x" << h << " RGB\n";

    std::vector<Detection> results = run_rknn_on_rgb(data, w, h);
    stbi_image_free(data);
    return results;
}
