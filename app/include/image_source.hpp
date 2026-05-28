#pragma once

#include "config.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct ImageFrame {
    std::string source;
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgb;

    bool has_rgb() const { return !rgb.empty() && width > 0 && height > 0; }
};

class ImageSource {
public:
    explicit ImageSource(InputConfig config);

    bool open();
    bool read(ImageFrame& frame);
    void close();

private:
    struct MappedBuffer {
        void* start = nullptr;
        size_t length = 0;
    };

    InputConfig config_;
    bool opened_ = false;
    bool consumed_image_ = false;
    int video_fd_ = -1;
    int camera_width_ = 0;
    int camera_height_ = 0;
    int camera_stride_ = 0;
    std::vector<MappedBuffer> camera_buffers_;
};
