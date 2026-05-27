#pragma once

#include "config.hpp"

#include <string>

struct ImageFrame {
    std::string source;
    int width = 0;
    int height = 0;
};

class ImageSource {
public:
    explicit ImageSource(InputConfig config);

    bool open();
    bool read(ImageFrame& frame);
    void close();

private:
    InputConfig config_;
    bool opened_ = false;
    bool consumed_image_ = false;
};
