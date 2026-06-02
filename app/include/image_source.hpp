// ============================================================================
// image_source.hpp — 图像采集模块头文件
//
// 定义了：
//   ImageFrame  — 单帧数据结构（NV12 + RGB + 原生 VI 帧句柄）
//   ImageSource — 相机/图片采集类
//   draw_rect_nv12 / draw_text_nv12 — HUD 叠加工具函数
//
// ImageFrame 支持三种数据载体：
//   1. nv12 — CPU 可访问的 NV12 拷贝（用于检测输入 + HUD 叠加）
//   2. rgb  — NV12→RGB 转换结果（用于需要 RGB 输入的检测模型）
//   3. native_video_frame — VI 原生帧句柄（用于直接送 VENC 编码）
//      这个句柄在 release() 时释放回 VI 驱动。
// ============================================================================

#pragma once

#include "config.hpp"

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

#ifdef USE_RKMPI
#include "rk_comm_video.h"
#endif

struct ImageFrame {
    std::string source;       // 来源标识（设备名或文件路径）
    int width = 0;            // 图像宽度（像素）
    int height = 0;           // 图像高度（像素）
    int stride = 0;           // 行跨度（字节），可能 > width
    uint32_t sequence = 0;    // 帧序号（来自硬件或软件计数器）
    size_t bytes_used = 0;    // 有效数据大小
    std::vector<uint8_t> rgb; // RGB 数据（用于检测输入）
    // NV12 原始数据（用于推流编码，避免 RGB→NV12 二次转换开销）
    std::vector<uint8_t> nv12;
    size_t nv12_size = 0;     // NV12 数据大小
#ifdef USE_RKMPI
    // VI 原生帧句柄（零拷贝推流用）
    bool has_native_video_frame = false;
    VIDEO_FRAME_INFO_S native_video_frame{}; // VI 帧（含 DMABUF）
    int native_vi_pipe = 0;    // VI pipe 编号
    int native_vi_channel = 0; // VI channel 编号
#endif

    bool has_rgb() const { return !rgb.empty() && width > 0 && height > 0; }
    bool has_nv12() const { return !nv12.empty() && width > 0 && height > 0; }
};

// NV12 帧上画矩形框（直接操作 Y 平面）
// xywh: 目标框在原图中的像素坐标
// color_y: Y 值（亮度，0=黑 255=白），框线颜色
void draw_rect_nv12(uint8_t* nv12, int width, int height, int stride,
                    int x, int y, int w, int h, uint8_t color_y, int thickness);
void draw_text_nv12(uint8_t* nv12, int width, int height, int stride,
                    int x, int y, const std::string& text, uint8_t color_y, int scale);
void convert_nv12_to_rgb(const uint8_t* nv12, int width, int height, int stride, int uv_stride,
                         std::vector<uint8_t>& rgb);

class ImageSource {
public:
    explicit ImageSource(InputConfig config);

    bool open();
    bool read(ImageFrame& frame, bool need_cpu_frame = true);
    void release(ImageFrame& frame);
    void close();

private:
    struct MappedBuffer {
        void* start = nullptr;
        size_t length = 0;
    };

    InputConfig config_;
    bool opened_ = false;
    bool consumed_image_ = false;
    bool use_rkmpi_vi_ = false;
    bool rkmpi_sys_inited_ = false;
    bool rkaiq_started_ = false;
    void* rkaiq_ctx_ = nullptr;
    bool rkmpi_vi_dev_enabled_ = false;
    bool rkmpi_vi_enabled_ = false;
    int vi_device_ = 0;
    int vi_pipe_ = 0;
    int vi_channel_ = 0;
    int video_fd_ = -1;
    int camera_width_ = 0;
    int camera_height_ = 0;
    int camera_stride_ = 0;
    size_t frames_read_ = 0;
    std::vector<MappedBuffer> camera_buffers_;
};
