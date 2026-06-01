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
    std::string source;
    int width = 0;
    int height = 0;
    int stride = 0;
    uint32_t sequence = 0;
    size_t bytes_used = 0;
    std::vector<uint8_t> rgb;
    // NV12 原始数据（用于推流编码，避免 RGB→NV12 二次转换开销）
    std::vector<uint8_t> nv12;
    size_t nv12_size = 0;
#ifdef USE_RKMPI
    bool has_native_video_frame = false;
    VIDEO_FRAME_INFO_S native_video_frame{};
    int native_vi_pipe = 0;
    int native_vi_channel = 0;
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

class ImageSource {
public:
    explicit ImageSource(InputConfig config);

    bool open();
    bool read(ImageFrame& frame, bool need_rgb = true);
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
