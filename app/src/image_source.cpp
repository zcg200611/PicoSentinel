// ============================================================================
// image_source.cpp — 图像采集模块
//
// 本文件负责从摄像头或图片文件获取视频帧，支持两种后端：
//
// 后端 1：RKMPI/VI（推荐，RV1106 硬件加速路径）
//   通过 Rockchip MPI 的 VI（Video Input）单元从 ISP 获取帧。
//   初始化顺序：
//     rkaiq 启动（AWB/AE/CCM）→ SYS Init → VI Dev Init → Dev Enable →
//     Dev Bind Pipe → Set Chn Attr → Enable Chn → GetChnFrame
//   输出 NV12 格式的 VIDEO_FRAME_INFO_S（带 DMABUF，可直接送 VENC）。
//
// 后端 2：V4L2（通用 Linux 视频路径，fallback）
//   通过标准的 V4L2（Video4Linux2）接口从 /dev/video* 设备读取帧。
//   使用 MMAP 方式映射内核缓冲区，输出 NV12 格式。
//
// 图片模式：
//   直接加载单张 JPG/PNG 文件（用于离线测试）。
//
// NV12 帧格式说明：
//   Y 平面：w × h 字节（亮度），UV 平面：w/2 × h/2 字节（色度）
//   UV 交错存储：U0 V0 U1 V1 U2 V2 ...
//   stride 可能 > width（硬件对齐填充），寻址必须用 stride。
// ============================================================================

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

#ifdef USE_RKMPI
#include "rk_aiq_user_api2_sysctl.h"
#include "rk_comm_sys.h"
#include "rk_comm_video.h"
#include "rk_comm_vi.h"
#include "rk_mpi_mb.h"
#include "rk_mpi_sys.h"
#include "rk_mpi_vi.h"
#endif

namespace {

// ============================================================================
// clamp_u8 — 将 int 值截取到 uint8 范围
// ============================================================================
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

// ============================================================================
// is_rkmpi_camera_device — 判断设备名是否是 RKMPI/VI 后端
// ============================================================================
bool is_rkmpi_camera_device(const std::string& device)
{
    return device == "rkmpi" || device == "mpi" || device == "vi" ||
           device == "rockit";
}

// ============================================================================
// rkaiq 回调函数
//
// rkaiq（Rockchip AIQ）是 ISP 的 3A（AE/AWB/AF）算法库。
// 它从 ISP 硬件接收统计数据，计算曝光/白平衡/对焦参数，写回 ISP。
//
// 这两个回调注册给 rkaiq，用于接收错误和帧起始事件。
// rkaiq_metadata_callback 在每帧 ISP 处理开始时被调用，打印 frame_id。
// ============================================================================
#ifdef USE_RKMPI
XCamReturn rkaiq_error_callback(rk_aiq_err_msg_t* msg)
{
    if (msg) {
        std::cerr << "RKAiq: error callback code=" << msg->err_code << '\n';
    }
    return XCAM_RETURN_NO_ERROR;
}

XCamReturn rkaiq_metadata_callback(rk_aiq_metas_t* meta)
{
    static int logged = 0;
    if (meta && logged < 2) {
        std::cout << "RKAiq: sof frame_id=" << meta->frame_id << '\n';
        ++logged;
    }
    return XCAM_RETURN_NO_ERROR;
}
#endif

} // namespace

void convert_nv12_to_rgb(const uint8_t* nv12, int width, int height, int stride, int uv_stride,
                         std::vector<uint8_t>& rgb)
{
    nv12_to_rgb(nv12, width, height, stride, uv_stride, rgb);
}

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

    // ==========================================================================
    // 相机采集入口
    // ==========================================================================
    if (config_.mode == "camera") {
        const std::string device = config_.camera_device.empty() ? "/dev/video14" : config_.camera_device;
        const int requested_w = config_.camera_width > 0 ? config_.camera_width : 320;
        const int requested_h = config_.camera_height > 0 ? config_.camera_height : 320;
        const int requested_fps = config_.camera_fps > 0 ? config_.camera_fps : -1;
#ifdef USE_RKMPI
        // ---- RKMPI/VI 后端（硬件加速，推荐） ----
        if (is_rkmpi_camera_device(device)) {
            vi_device_ = 0;
            vi_pipe_ = vi_device_;
            vi_channel_ = config_.camera_channel >= 0 ? config_.camera_channel : 0;
            std::cout << "camera input: backend=RKMPI/VI dev=" << vi_device_
                      << " pipe=" << vi_pipe_
                      << " channel=" << vi_channel_
                      << " request=" << requested_w << "x" << requested_h
                      << " fps=" << requested_fps
                      << " format=NV12\n";

            // ================================================================
            // 第一步：启动 rkaiq（ISP 3A 引擎）
            //   rkaiq 加载传感器的 IQ 校准文件（/etc/iqfiles/），运行 AWB
            //   （自动白平衡）、AE（自动曝光）、CCM（色彩校正）算法。
            //   这是画面色彩正确的关键——没有这步画面会严重偏色。
            // ================================================================
            if (!config_.iq_dir.empty()) {
                rk_aiq_static_info_t static_info;
                std::memset(&static_info, 0, sizeof(static_info));
                XCamReturn aiq_ret = rk_aiq_uapi2_sysctl_enumStaticMetas(vi_device_, &static_info);
                if (aiq_ret != XCAM_RETURN_NO_ERROR) {
                    std::cerr << "RKAiq: enum static metas failed: " << aiq_ret << '\n';
                    return false;
                }
                std::cout << "RKAiq: sensor=" << static_info.sensor_info.sensor_name
                          << " iq_dir=" << config_.iq_dir << '\n';
                setenv("HDR_MODE", "0", 1);
                auto* aiq_ctx = rk_aiq_uapi2_sysctl_init(static_info.sensor_info.sensor_name,
                                                         config_.iq_dir.c_str(),
                                                         rkaiq_error_callback,
                                                         rkaiq_metadata_callback);
                if (!aiq_ctx) {
                    std::cerr << "RKAiq: rk_aiq_uapi2_sysctl_init failed\n";
                    return false;
                }
                rkaiq_ctx_ = aiq_ctx;
                aiq_ret = rk_aiq_uapi2_sysctl_prepare(aiq_ctx, 0, 0,
                                                       RK_AIQ_WORKING_MODE_NORMAL);
                if (aiq_ret != XCAM_RETURN_NO_ERROR) {
                    std::cerr << "RKAiq: rk_aiq_uapi2_sysctl_prepare failed: "
                              << aiq_ret << '\n';
                    rk_aiq_uapi2_sysctl_deinit(aiq_ctx);
                    rkaiq_ctx_ = nullptr;
                    return false;
                }
                aiq_ret = rk_aiq_uapi2_sysctl_start(aiq_ctx);
                if (aiq_ret != XCAM_RETURN_NO_ERROR) {
                    std::cerr << "RKAiq: rk_aiq_uapi2_sysctl_start failed: "
                              << aiq_ret << '\n';
                    rk_aiq_uapi2_sysctl_deinit(aiq_ctx);
                    rkaiq_ctx_ = nullptr;
                    return false;
                }
                rkaiq_started_ = true;
                std::cout << "RKAiq: started with IQ directory " << config_.iq_dir << '\n';
            } else {
                std::cout << "RKAiq: disabled because iq_dir is empty\n";
            }

            // ================================================================
            // 第二步：初始化 Rockchip MPI 系统
            //   SYS（系统模块）是整个 RKMPI 框架的基础，提供内存管理、
            //   模块间通信等核心服务。
            //   如果已被其他模块（如 Streamer）初始化，会返回 BUSY，正常。
            // ================================================================
            RK_S32 ret = RK_MPI_SYS_Init();
            if (ret == RK_SUCCESS) {
                rkmpi_sys_inited_ = true;
            } else if (ret == RK_ERR_SYS_BUSY) {
                rkmpi_sys_inited_ = false;
                std::cout << "RKMPI/VI: RK_MPI_SYS already initialized, reusing existing system\n";
            } else {
                std::cerr << "RKMPI/VI: RK_MPI_SYS_Init failed: 0x"
                          << std::hex << ret << std::dec << '\n';
                return false;
            }

            // ================================================================
            // 第三步：初始化 VI 设备（硬件视频输入单元）
            //
            // VI 设备初始化顺序（必须严格执行）：
            //   1. GetDevAttr → 获取当前设备属性
            //      如果返回 NOT_CONFIG，说明还没配置过，需要 SetDevAttr。
            //   2. GetDevIsEnable → 检查设备是否已使能
            //      如果未使能，需要：
            //        a. EnableDev → 使能设备
            //        b. SetDevBindPipe → 将设备绑定到 pipe（管道）
            //   3. SetChnAttr → 设置通道属性（分辨率、格式等）
            //   4. EnableChn → 使能通道，开始接收帧
            //
            // 注意：dev=0, pipe=0, channel=0 是 RV1106 的默认配置。
            // 如果有其他进程已经初始化了 VI（如 rkipc），GetDevIsEnable
            // 会返回 SUCCESS，可以直接复用。
            // ================================================================

            // 3a. 获取/设置设备属性
            VI_DEV_ATTR_S dev_attr;
            std::memset(&dev_attr, 0, sizeof(dev_attr));
            ret = RK_MPI_VI_GetDevAttr(vi_device_, &dev_attr);
            if (ret == RK_ERR_VI_NOT_CONFIG) {
                // 设备未配置，使用默认属性配置
                ret = RK_MPI_VI_SetDevAttr(vi_device_, &dev_attr);
                if (ret != RK_SUCCESS) {
                    std::cerr << "RKMPI/VI: RK_MPI_VI_SetDevAttr failed: 0x"
                              << std::hex << ret << std::dec << '\n';
                    return false;
                }
            } else if (ret != RK_SUCCESS) {
                std::cerr << "RKMPI/VI: RK_MPI_VI_GetDevAttr failed: 0x"
                          << std::hex << ret << std::dec << '\n';
                return false;
            }

            // 3b. 使能设备 + 绑定 pipe
            ret = RK_MPI_VI_GetDevIsEnable(vi_device_);
            if (ret != RK_SUCCESS) {
                // 设备未使能，按顺序使能并绑定 pipe
                ret = RK_MPI_VI_EnableDev(vi_device_);
                if (ret != RK_SUCCESS) {
                    std::cerr << "RKMPI/VI: RK_MPI_VI_EnableDev failed: 0x"
                              << std::hex << ret << std::dec << '\n';
                    return false;
                }
                rkmpi_vi_dev_enabled_ = true;

                // 将 video device 0 绑定到 pipe 0
                VI_DEV_BIND_PIPE_S bind_pipe;
                std::memset(&bind_pipe, 0, sizeof(bind_pipe));
                bind_pipe.u32Num = 1;
                bind_pipe.PipeId[0] = vi_pipe_;
                ret = RK_MPI_VI_SetDevBindPipe(vi_device_, &bind_pipe);
                if (ret != RK_SUCCESS) {
                    std::cerr << "RKMPI/VI: RK_MPI_VI_SetDevBindPipe failed: 0x"
                              << std::hex << ret << std::dec << '\n';
                    return false;
                }
            } else {
                std::cout << "RKMPI/VI: dev already enabled, reuse dev=" << vi_device_ << '\n';
            }

            // ================================================================
            // 第四步：配置并使能 VI 通道
            //
            // VI_CHN_ATTR_S 关键字段：
            //   stIspOpt.u32BufCount = 3    → 3 个缓冲区轮流使用
            //   enMemoryType = DMABUF       → 用 DMA 缓冲区（零拷贝关键）
            //   stMaxSize                   → ISP 最大输出分辨率
            //   stSize                      → 实际请求的分辨率
            //   enPixelFormat = YUV420SP    → NV12 格式
            //   u32Depth = 1                → 队列深度（=1 时 GetChnFrame
            //                                  不会累积队列，每帧都要 Get）
            //
            // DMABUF 模式：VI 直接将 ISP 输出的帧共享给 VENC，
            // 不经过 CPU 内存拷贝，延迟和带宽都最优。
            // ================================================================
            VI_CHN_ATTR_S attr;
            std::memset(&attr, 0, sizeof(attr));
            attr.stIspOpt.u32BufCount = 3;
            attr.stIspOpt.enMemoryType = VI_V4L2_MEMORY_TYPE_DMABUF;
            attr.stIspOpt.stMaxSize.u32Width = static_cast<RK_U32>(requested_w);
            attr.stIspOpt.stMaxSize.u32Height = static_cast<RK_U32>(requested_h);
            // 实际输出分辨率（可小于 stMaxSize，ISP 会缩放）
            attr.stSize.u32Width = static_cast<RK_U32>(requested_w);
            attr.stSize.u32Height = static_cast<RK_U32>(requested_h);
            attr.enPixelFormat = RK_FMT_YUV420SP;   // NV12
            attr.enCompressMode = COMPRESS_MODE_NONE;
            attr.stFrameRate.s32SrcFrameRate = requested_fps;
            attr.stFrameRate.s32DstFrameRate = requested_fps;
            attr.u32Depth = 1;

            ret = RK_MPI_VI_SetChnAttr(vi_pipe_, vi_channel_, &attr);
            if (ret != RK_SUCCESS) {
                std::cerr << "RKMPI/VI: RK_MPI_VI_SetChnAttr failed: 0x"
                          << std::hex << ret << std::dec << '\n';
                return false;
            }
            ret = RK_MPI_VI_EnableChn(vi_pipe_, vi_channel_);
            if (ret != RK_SUCCESS) {
                std::cerr << "RKMPI/VI: RK_MPI_VI_EnableChn failed: 0x"
                          << std::hex << ret << std::dec << '\n';
                return false;
            }

            use_rkmpi_vi_ = true;
            rkmpi_vi_enabled_ = true;
            camera_width_ = requested_w;
            camera_height_ = requested_h;
            camera_stride_ = requested_w;
            opened_ = true;
            frames_read_ = 0;
            return true;
        }
#else
        if (is_rkmpi_camera_device(device)) {
            std::cerr << "RKMPI/VI camera backend is not compiled in this build\n";
            return false;
        }
#endif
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

bool ImageSource::read(ImageFrame& frame, bool need_cpu_frame)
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

    // ==========================================================================
    // 相机帧读取
    // ==========================================================================
    if (config_.mode == "camera") {
#ifdef USE_RKMPI
        // ---- RKMPI/VI 后端读取帧 ----
        if (use_rkmpi_vi_) {
            // 从 VI 通道获取一帧
            // VI_GetChnFrame 返回的是 DMABUF 句柄，不拷贝数据。
            // 需要用完后调用 VI_ReleaseChnFrame 释放。
            // 最后一个参数 2000 = 超时时间（毫秒）。
            VIDEO_FRAME_INFO_S vi_frame;
            std::memset(&vi_frame, 0, sizeof(vi_frame));
            const RK_S32 ret = RK_MPI_VI_GetChnFrame(vi_pipe_, vi_channel_, &vi_frame, 2000);
            if (ret != RK_SUCCESS) {
                std::cerr << "RKMPI/VI: RK_MPI_VI_GetChnFrame failed: 0x"
                          << std::hex << ret << std::dec << '\n';
                return false;
            }

            const VIDEO_FRAME_S& src = vi_frame.stVFrame;
            const int width = static_cast<int>(src.u32Width);
            const int height = static_cast<int>(src.u32Height);
            const int src_stride = src.u32VirWidth > 0
                ? static_cast<int>(src.u32VirWidth)
                : width;
            const int src_vir_height = src.u32VirHeight > 0
                ? static_cast<int>(src.u32VirHeight)
                : height;
            const uint8_t* src_base = src.pMbBlk
                ? static_cast<const uint8_t*>(RK_MPI_MB_Handle2VirAddr(src.pMbBlk))
                : static_cast<const uint8_t*>(src.pVirAddr[0]);
            if (!src_base || width <= 0 || height <= 0 || src_stride <= 0 || src_vir_height < height) {
                std::cerr << "RKMPI/VI: invalid frame buffer"
                          << " base=" << static_cast<const void*>(src_base)
                          << " " << width << "x" << height
                          << " stride=" << src_stride
                          << " vir_height=" << src_vir_height << '\n';
                RK_MPI_VI_ReleaseChnFrame(vi_pipe_, vi_channel_, &vi_frame);
                return false;
            }

            camera_width_ = width;
            camera_height_ = height;
            camera_stride_ = src_stride;
            frame.source = "rkmpi";
            frame.width = camera_width_;
            frame.height = camera_height_;
            frame.stride = camera_stride_;
            frame.sequence = static_cast<uint32_t>(frames_read_);
            frame.bytes_used = static_cast<size_t>(camera_stride_) * camera_height_ * 3 / 2;
#ifdef USE_RKMPI
            frame.has_native_video_frame = true;
            frame.native_video_frame = vi_frame;
            frame.native_vi_pipe = vi_pipe_;
            frame.native_vi_channel = vi_channel_;
#endif

            if (need_cpu_frame) {
                // 推理帧才拷贝 NV12 到 CPU 内存。非推理帧走 VI 原生帧直通，
                // 避免每帧 Y/UV memcpy 影响 30fps 推流。
                const size_t nv12_len = static_cast<size_t>(camera_stride_) * camera_height_ * 3 / 2;
                frame.nv12.resize(nv12_len);
                uint8_t* dst_y = frame.nv12.data();
                uint8_t* dst_uv = frame.nv12.data() + static_cast<size_t>(camera_stride_) * camera_height_;
                const uint8_t* src_y = src_base;
                const uint8_t* src_uv = src_base + static_cast<size_t>(src_stride) * src_vir_height;
                for (int y = 0; y < camera_height_; ++y) {
                    std::memcpy(dst_y + static_cast<size_t>(y) * camera_stride_,
                                src_y + static_cast<size_t>(y) * src_stride,
                                static_cast<size_t>(camera_width_));
                }
                for (int y = 0; y < camera_height_ / 2; ++y) {
                    std::memcpy(dst_uv + static_cast<size_t>(y) * camera_stride_,
                                src_uv + static_cast<size_t>(y) * src_stride,
                                static_cast<size_t>(camera_width_));
                }
                frame.nv12_size = nv12_len;
            }

            if (frames_read_ == 0) {
                std::cout << "RKMPI/VI frame: " << camera_width_ << "x" << camera_height_
                          << " stride=" << camera_stride_
                          << " vir_height=" << src_vir_height
                          << " pixel_format=" << src.enPixelFormat
                          << " color_gamut=" << src.enColorGamut
                          << " pts=" << src.u64PTS << '\n';
            }
            ++frames_read_;

            return true;
        }
#endif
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

void ImageSource::release(ImageFrame& frame)
{
#ifdef USE_RKMPI
    if (frame.has_native_video_frame) {
        RK_MPI_VI_ReleaseChnFrame(frame.native_vi_pipe, frame.native_vi_channel,
                                  &frame.native_video_frame);
        frame.has_native_video_frame = false;
        std::memset(&frame.native_video_frame, 0, sizeof(frame.native_video_frame));
    }
#else
    (void)frame;
#endif
}

void ImageSource::close()
{
    if (config_.mode == "camera") {
#ifdef USE_RKMPI
        if (use_rkmpi_vi_) {
            if (rkmpi_vi_enabled_) {
                RK_MPI_VI_DisableChn(vi_pipe_, vi_channel_);
                rkmpi_vi_enabled_ = false;
            }
            if (rkmpi_vi_dev_enabled_) {
                RK_MPI_VI_DisableDev(vi_device_);
                rkmpi_vi_dev_enabled_ = false;
            }
            if (rkaiq_started_ && rkaiq_ctx_) {
                rk_aiq_uapi2_sysctl_stop(static_cast<rk_aiq_sys_ctx_t*>(rkaiq_ctx_), false);
                rk_aiq_uapi2_sysctl_deinit(static_cast<rk_aiq_sys_ctx_t*>(rkaiq_ctx_));
                rkaiq_started_ = false;
                rkaiq_ctx_ = nullptr;
                std::cout << "RKAiq: stopped\n";
            }
            use_rkmpi_vi_ = false;
            opened_ = false;
            return;
        }
#endif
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
void draw_rect_nv12(uint8_t* nv12, int width, int height, int stride,
                    int x, int y, int w, int h, uint8_t color_y, int thickness)
{
    if (!nv12 || width <= 0 || height <= 0 || stride <= 0) {
        return;
    }

    // 裁剪到帧内
    const int x1 = std::max(0, x);
    const int y1 = std::max(0, y);
    const int x2 = std::min(width - 1, x + w - 1);
    const int y2 = std::min(height - 1, y + h - 1);
    if (x2 < x1 || y2 < y1) {
        return;
    }

    // Y 平面：画水平线（上下边）
    for (int t = 0; t < thickness; ++t) {
        const int row_top = std::min(y1 + t, y2);
        const int row_bot = std::max(y2 - t, y1);
        for (int px = x1; px <= x2; ++px) {
            nv12[row_top * stride + px] = color_y;
            nv12[row_bot * stride + px] = color_y;
        }
        // 画竖直线（左右边）
        for (int py = y1; py <= y2; ++py) {
            nv12[py * stride + std::min(x1 + t, x2)] = color_y;
            nv12[py * stride + std::max(x2 - t, x1)] = color_y;
        }
    }
}

namespace {

const char* glyph_3x5(char ch, int row)
{
    switch (ch) {
    case '0': { static const char* g[] = {"111", "101", "101", "101", "111"}; return g[row]; }
    case '1': { static const char* g[] = {"010", "110", "010", "010", "111"}; return g[row]; }
    case '2': { static const char* g[] = {"111", "001", "111", "100", "111"}; return g[row]; }
    case '3': { static const char* g[] = {"111", "001", "111", "001", "111"}; return g[row]; }
    case '4': { static const char* g[] = {"101", "101", "111", "001", "001"}; return g[row]; }
    case '5': { static const char* g[] = {"111", "100", "111", "001", "111"}; return g[row]; }
    case '6': { static const char* g[] = {"111", "100", "111", "101", "111"}; return g[row]; }
    case '7': { static const char* g[] = {"111", "001", "010", "010", "010"}; return g[row]; }
    case '8': { static const char* g[] = {"111", "101", "111", "101", "111"}; return g[row]; }
    case '9': { static const char* g[] = {"111", "101", "111", "001", "111"}; return g[row]; }
    case 'A': { static const char* g[] = {"111", "101", "111", "101", "101"}; return g[row]; }
    case 'B': { static const char* g[] = {"110", "101", "110", "101", "110"}; return g[row]; }
    case 'D': { static const char* g[] = {"110", "101", "101", "101", "110"}; return g[row]; }
    case 'E': { static const char* g[] = {"111", "100", "110", "100", "111"}; return g[row]; }
    case 'F': { static const char* g[] = {"111", "100", "110", "100", "100"}; return g[row]; }
    case 'I': { static const char* g[] = {"111", "010", "010", "010", "111"}; return g[row]; }
    case 'K': { static const char* g[] = {"101", "101", "110", "101", "101"}; return g[row]; }
    case 'M': { static const char* g[] = {"101", "111", "111", "101", "101"}; return g[row]; }
    case 'N': { static const char* g[] = {"101", "111", "111", "111", "101"}; return g[row]; }
    case 'O': { static const char* g[] = {"111", "101", "101", "101", "111"}; return g[row]; }
    case 'P': { static const char* g[] = {"111", "101", "111", "100", "100"}; return g[row]; }
    case 'R': { static const char* g[] = {"110", "101", "110", "101", "101"}; return g[row]; }
    case 'S': { static const char* g[] = {"111", "100", "111", "001", "111"}; return g[row]; }
    case 'T': { static const char* g[] = {"111", "010", "010", "010", "010"}; return g[row]; }
    case 'W': { static const char* g[] = {"101", "101", "111", "111", "101"}; return g[row]; }
    case 'X': { static const char* g[] = {"101", "101", "010", "101", "101"}; return g[row]; }
    case '.': { static const char* g[] = {"000", "000", "000", "000", "010"}; return g[row]; }
    case ':': { static const char* g[] = {"000", "010", "000", "010", "000"}; return g[row]; }
    default:  { static const char* g[] = {"000", "000", "000", "000", "000"}; return g[row]; }
    }
}

void fill_rect_y(uint8_t* nv12, int width, int height, int stride,
                 int x, int y, int w, int h, uint8_t color_y)
{
    const int x1 = std::max(0, x);
    const int y1 = std::max(0, y);
    const int x2 = std::min(width, x + w);
    const int y2 = std::min(height, y + h);
    if (x2 <= x1 || y2 <= y1) {
        return;
    }
    for (int py = y1; py < y2; ++py) {
        std::memset(nv12 + static_cast<size_t>(py) * stride + x1, color_y,
                    static_cast<size_t>(x2 - x1));
    }
}

} // namespace

void draw_text_nv12(uint8_t* nv12, int width, int height, int stride,
                    int x, int y, const std::string& text, uint8_t color_y, int scale)
{
    if (!nv12 || width <= 0 || height <= 0 || stride <= 0 || scale <= 0) {
        return;
    }

    const int glyph_w = 3 * scale;
    const int glyph_h = 5 * scale;
    const int advance = glyph_w + scale;
    const int bg_w = static_cast<int>(text.size()) * advance + scale;
    const int bg_h = glyph_h + 2 * scale;
    fill_rect_y(nv12, width, height, stride, x - scale, y - scale, bg_w, bg_h, 32);

    int cursor_x = x;
    for (char ch : text) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
        for (int row = 0; row < 5; ++row) {
            const char* bits = glyph_3x5(ch, row);
            for (int col = 0; col < 3; ++col) {
                if (bits[col] != '1') {
                    continue;
                }
                fill_rect_y(nv12, width, height, stride,
                            cursor_x + col * scale, y + row * scale,
                            scale, scale, color_y);
            }
        }
        cursor_x += advance;
    }
}
