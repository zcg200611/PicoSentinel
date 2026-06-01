#include "image_source.hpp"

#include <algorithm>
#include <cstring>
#include <cerrno>
#include <fstream>
#include <iostream>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/select.h>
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
        frames_read_ = 0;
        return true;
    }

    std::cerr << "unsupported input mode: " << config_.mode << '\n';
    return false;
}

bool ImageSource::read(ImageFrame& frame, bool need_rgb)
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
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(video_fd_, &fds);

        timeval timeout;
        timeout.tv_sec = 2;
        timeout.tv_usec = 0;

        const int ready = select(video_fd_ + 1, &fds, nullptr, nullptr, &timeout);
        if (ready < 0) {
            if (errno == EINTR) {
                return false;
            }
            std::cerr << "camera select failed: " << std::strerror(errno) << '\n';
            return false;
        }
        if (ready == 0) {
            std::cerr << "camera frame wait timed out\n";
            return false;
        }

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
        frame.stride = camera_stride_;
        frame.sequence = buf.sequence;
        frame.bytes_used = planes[0].bytesused;

        // 保留 NV12 原始数据（推流编码用）
        const size_t nv12_len = camera_stride_ * camera_height_ * 3 / 2;
        frame.nv12.resize(nv12_len);
        const uint8_t* nv12_src = static_cast<const uint8_t*>(camera_buffers_[buf.index].start);
        std::memcpy(frame.nv12.data(), nv12_src, nv12_len);
        frame.nv12_size = nv12_len;

        if (need_rgb) {
            nv12_to_rgb(nv12_src, camera_width_, camera_height_, camera_stride_, camera_stride_, frame.rgb);
        }

        if (frames_read_ == 0) {
            std::cout << "camera frame: " << camera_width_ << "x" << camera_height_
                      << " bytesused=" << planes[0].bytesused
                      << " seq=" << buf.sequence << '\n';
        }
        ++frames_read_;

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

// ============================================================================
// NV12 帧上画矩形框
// ============================================================================
// NV12 格式：Y 平面在前 (w×h)，UV 交错平面在后 (w/2 × h/2)
// 这里只操作 Y 平面来控制亮度（简单高效，适合画框线）
void draw_rect_nv12(uint8_t* nv12, int nv12_w, int nv12_h,
                    int x, int y, int w, int h, uint8_t color_y, int thickness)
{
    // 裁剪到帧内
    const int x1 = std::max(0, x);
    const int y1 = std::max(0, y);
    const int x2 = std::min(nv12_w - 1, x + w - 1);
    const int y2 = std::min(nv12_h - 1, y + h - 1);

    // Y 平面：画水平线（上下边）
    for (int t = 0; t < thickness; ++t) {
        const int row_top = std::min(y1 + t, y2);
        const int row_bot = std::max(y2 - t, y1);
        for (int px = x1; px <= x2; ++px) {
            nv12[row_top * nv12_w + px] = color_y;
            nv12[row_bot * nv12_w + px] = color_y;
        }
        // 画竖直线（左右边）
        for (int py = y1; py <= y2; ++py) {
            nv12[py * nv12_w + std::min(x1 + t, x2)] = color_y;
            nv12[py * nv12_w + std::max(x2 - t, x1)] = color_y;
        }
    }
}
