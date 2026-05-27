#include "image_source.hpp"

#include <fstream>
#include <iostream>
#include <utility>

ImageSource::ImageSource(InputConfig config)
    : config_(std::move(config))
{
}

bool ImageSource::open()
{
    if (config_.mode == "image") {
        std::ifstream image(config_.image_path, std::ios::binary);
        if (!image) {
            std::cerr << "failed to open input image: " << config_.image_path << '\n';
            return false;
        }

        opened_ = true;
        consumed_image_ = false;
        return true;
    }

    if (config_.mode == "camera") {
        std::cout << "camera input placeholder: " << config_.camera_device << '\n';
        opened_ = true;
        return true;
    }

    std::cerr << "unsupported input mode: " << config_.mode << '\n';
    return false;
}

bool ImageSource::read(ImageFrame& frame)
{
    if (!opened_) {
        return false;
    }

    if (config_.mode == "image") {
        if (consumed_image_) {
            return false;
        }

        frame.source = config_.image_path;
        consumed_image_ = true;
        return true;
    }

    if (config_.mode == "camera") {
        frame.source = config_.camera_device;
        std::cout << "camera frame read is not connected yet" << '\n';
        return false;
    }

    return false;
}

void ImageSource::close()
{
    opened_ = false;
}
