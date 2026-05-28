#include "image_source.hpp"

#include <algorithm>
#include <cstring>
#include <cerrno>
#include <fstream>
#include <iostream>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

namespace {

uint8_t clamp_u8(int value)
{
    return static_cast<uint8_t>(std::max(0, std::min(255, value)));
}

void nv12_to_rgb(const uint8_t* nv12, int width, int height, int stride, int uv_stride,
                 std::vector<uint8_t>& rgb)
{
    rgb.resize(static_cast<size_t>(width) * height * 3);
    const uint8_t* y_plane = nv12;
    const uint8_t* uv_plane = nv12 + static_cast<size_t>(stride) * height;

    for (int y = 0; y < height; ++y) {
        const uint8_t* y_row = y_plane + static_cast<size_t>(y) * stride;
        const uint8_t* uv_row = uv_plane + static_cast<size_t>(y / 2) * uv_stride;
        for (int x = 0; x < width; ++x) {
            const int y_value = static_cast<int>(y_row[x]);
            const int u = static_cast<int>(uv_row[(x / 2) * 2 + 0]) - 128;
            const int v = static_cast<int>(uv_row[(x / 2) * 2 + 1]) - 128;

            const int c = y_value - 16;
            const int r = (298 * c + 409 * v + 128) >> 8;
            const int g = (298 * c - 100 * u - 208 * v + 128) >> 8;
            const int b = (298 * c + 516 * u + 128) >> 8;

            const size_t out = (static_cast<size_t>(y) * width + x) * 3;
            rgb[out + 0] = clamp_u8(r);
            rgb[out + 1] = clamp_u8(g);
            rgb[out + 2] = clamp_u8(b);
        }
    }
}

int xioctl(int fd, unsigned long request, void* arg)
{
    int ret;
    do {
        ret = ioctl(fd, request, arg);
    } while (ret == -1 && errno == EINTR);
    return ret;
}

const char* fourcc_to_string(uint32_t fourcc, char (&text)[5])
{
    text[0] = static_cast<char>(fourcc & 0xff);
    text[1] = static_cast<char>((fourcc >> 8) & 0xff);
    text[2] = static_cast<char>((fourcc >> 16) & 0xff);
    text[3] = static_cast<char>((fourcc >> 24) & 0xff);
    text[4] = '\0';
    return text;
}

} // namespace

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
        const std::string device = config_.camera_device.empty() ? "/dev/video14" : config_.camera_device;
        const int requested_w = config_.camera_width > 0 ? config_.camera_width : 320;
        const int requested_h = config_.camera_height > 0 ? config_.camera_height : 320;
        std::cout << "camera input: device=" << device
                  << " request=" << requested_w << "x" << requested_h
                  << " format=NV12\n";

        video_fd_ = ::open(device.c_str(), O_RDWR);
        if (video_fd_ < 0) {
            std::cerr << "failed to open camera device " << device
                      << ": " << std::strerror(errno) << '\n';
            return false;
        }

        v4l2_format fmt;
        std::memset(&fmt, 0, sizeof(fmt));
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        fmt.fmt.pix_mp.width = static_cast<uint32_t>(requested_w);
        fmt.fmt.pix_mp.height = static_cast<uint32_t>(requested_h);
        fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
        fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
        fmt.fmt.pix_mp.num_planes = 1;
        if (xioctl(video_fd_, VIDIOC_S_FMT, &fmt) < 0) {
            std::cerr << "VIDIOC_S_FMT failed for " << device
                      << ": " << std::strerror(errno) << '\n';
            close();
            return false;
        }

        camera_width_ = static_cast<int>(fmt.fmt.pix_mp.width);
        camera_height_ = static_cast<int>(fmt.fmt.pix_mp.height);
        camera_stride_ = static_cast<int>(fmt.fmt.pix_mp.plane_fmt[0].bytesperline);
        if (camera_stride_ <= 0) camera_stride_ = camera_width_;

        char fourcc[5];
        std::cout << "camera actual: " << camera_width_ << "x" << camera_height_
                  << " stride=" << camera_stride_
                  << " format=" << fourcc_to_string(fmt.fmt.pix_mp.pixelformat, fourcc)
                  << " sizeimage=" << fmt.fmt.pix_mp.plane_fmt[0].sizeimage << '\n';

        v4l2_requestbuffers req;
        std::memset(&req, 0, sizeof(req));
        req.count = 3;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        req.memory = V4L2_MEMORY_MMAP;
        if (xioctl(video_fd_, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
            std::cerr << "VIDIOC_REQBUFS failed for " << device
                      << ": " << std::strerror(errno) << '\n';
            close();
            return false;
        }

        camera_buffers_.resize(req.count);
        for (uint32_t i = 0; i < req.count; ++i) {
            v4l2_buffer buf;
            v4l2_plane planes[VIDEO_MAX_PLANES];
            std::memset(&buf, 0, sizeof(buf));
            std::memset(planes, 0, sizeof(planes));
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            buf.memory = V4L2_MEMORY_MMAP;
            buf.index = i;
            buf.length = 1;
            buf.m.planes = planes;
            if (xioctl(video_fd_, VIDIOC_QUERYBUF, &buf) < 0) {
                std::cerr << "VIDIOC_QUERYBUF failed: " << std::strerror(errno) << '\n';
                close();
                return false;
            }

            camera_buffers_[i].length = planes[0].length;
            camera_buffers_[i].start = mmap(nullptr, planes[0].length, PROT_READ | PROT_WRITE,
                                            MAP_SHARED, video_fd_, planes[0].m.mem_offset);
            if (camera_buffers_[i].start == MAP_FAILED) {
                camera_buffers_[i].start = nullptr;
                std::cerr << "mmap camera buffer failed: " << std::strerror(errno) << '\n';
                close();
                return false;
            }

            if (xioctl(video_fd_, VIDIOC_QBUF, &buf) < 0) {
                std::cerr << "VIDIOC_QBUF failed: " << std::strerror(errno) << '\n';
                close();
                return false;
            }
        }

        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        if (xioctl(video_fd_, VIDIOC_STREAMON, &type) < 0) {
            std::cerr << "VIDIOC_STREAMON failed: " << std::strerror(errno) << '\n';
            close();
            return false;
        }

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
        v4l2_buffer buf;
        v4l2_plane planes[VIDEO_MAX_PLANES];
        std::memset(&buf, 0, sizeof(buf));
        std::memset(planes, 0, sizeof(planes));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.length = 1;
        buf.m.planes = planes;

        if (xioctl(video_fd_, VIDIOC_DQBUF, &buf) < 0) {
            std::cerr << "VIDIOC_DQBUF failed: " << std::strerror(errno) << '\n';
            return false;
        }

        if (buf.index >= camera_buffers_.size() || !camera_buffers_[buf.index].start) {
            std::cerr << "invalid camera buffer index: " << buf.index << '\n';
            return false;
        }

        frame.source = config_.camera_device;
        frame.width = camera_width_;
        frame.height = camera_height_;
        nv12_to_rgb(static_cast<const uint8_t*>(camera_buffers_[buf.index].start),
                    camera_width_, camera_height_, camera_stride_, camera_stride_, frame.rgb);

        std::cout << "camera frame: " << camera_width_ << "x" << camera_height_
                  << " bytesused=" << planes[0].bytesused
                  << " seq=" << buf.sequence << '\n';

        if (xioctl(video_fd_, VIDIOC_QBUF, &buf) < 0) {
            std::cerr << "VIDIOC_QBUF failed after read: " << std::strerror(errno) << '\n';
            return false;
        }
        return true;
    }

    return false;
}

void ImageSource::close()
{
    if (config_.mode == "camera") {
        if (video_fd_ >= 0) {
            v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            xioctl(video_fd_, VIDIOC_STREAMOFF, &type);
        }
        for (auto& buffer : camera_buffers_) {
            if (buffer.start && buffer.length > 0) {
                munmap(buffer.start, buffer.length);
                buffer.start = nullptr;
                buffer.length = 0;
            }
        }
        camera_buffers_.clear();
        if (video_fd_ >= 0) {
            ::close(video_fd_);
            video_fd_ = -1;
        }
    }
    opened_ = false;
}
