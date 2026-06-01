#include "streamer.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <string>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <jpeglib.h>

#ifdef USE_RKMPI
#include "rk_comm_rc.h"
#include "rk_comm_sys.h"
#include "rk_comm_video.h"
#include "rk_comm_venc.h"
#include "rk_mpi_mb.h"
#include "rk_mpi_sys.h"
#include "rk_mpi_venc.h"
#include "rtsp_demo.h"
#endif

namespace {

constexpr const char* kBoundary = "luckfoxmjpeg";
constexpr size_t kJpegBufferSize = 16 * 1024;
constexpr float kRtspUvCorrectionStrength = 1.00f;
constexpr double kRtspTargetUMean = 136.0;
constexpr double kRtspTargetVMean = 132.0;

struct ChromaStats {
    double even_mean = 0.0;
    double odd_mean = 0.0;
};

struct VectorJpegDestination {
    jpeg_destination_mgr pub;
    std::vector<uint8_t>* out = nullptr;
    JOCTET buffer[kJpegBufferSize];
};

uint8_t clamp_u8(int value)
{
    return static_cast<uint8_t>(std::max(0, std::min(255, value)));
}

ChromaStats measure_chroma_plane(const uint8_t* uv_plane, int width, int height, int stride)
{
    ChromaStats stats;
    if (!uv_plane || width <= 0 || height <= 0 || stride <= 0) {
        return stats;
    }

    const int uv_height = height / 2;
    const int visible_uv_bytes = std::min(stride, width & ~1);
    if (uv_height <= 0 || visible_uv_bytes <= 0) {
        return stats;
    }

    uint64_t even_sum = 0;
    uint64_t odd_sum = 0;
    uint64_t samples = 0;
    for (int y = 0; y < uv_height; ++y) {
        const uint8_t* row = uv_plane + static_cast<size_t>(y) * stride;
        for (int x = 0; x + 1 < visible_uv_bytes; x += 2) {
            even_sum += row[x];
            odd_sum += row[x + 1];
            ++samples;
        }
    }

    if (samples > 0) {
        stats.even_mean = static_cast<double>(even_sum) / static_cast<double>(samples);
        stats.odd_mean = static_cast<double>(odd_sum) / static_cast<double>(samples);
    }
    return stats;
}

void correct_nv12_chroma_plane(uint8_t* uv_plane, int width, int height, int stride,
                               float strength)
{
    if (!uv_plane || width <= 0 || height <= 0 || stride <= 0 || strength <= 0.0f) {
        return;
    }

    const ChromaStats stats = measure_chroma_plane(uv_plane, width, height, stride);
    const double u_offset = (kRtspTargetUMean - stats.even_mean) * static_cast<double>(strength);
    const double v_offset = (kRtspTargetVMean - stats.odd_mean) * static_cast<double>(strength);
    const int u_offset_i = static_cast<int>(u_offset >= 0.0 ? u_offset + 0.5 : u_offset - 0.5);
    const int v_offset_i = static_cast<int>(v_offset >= 0.0 ? v_offset + 0.5 : v_offset - 0.5);
    const int uv_height = height / 2;
    const int visible_uv_bytes = std::min(stride, width & ~1);
    for (int y = 0; y < uv_height; ++y) {
        uint8_t* row = uv_plane + static_cast<size_t>(y) * stride;
        for (int x = 0; x + 1 < visible_uv_bytes; x += 2) {
            row[x] = clamp_u8(static_cast<int>(row[x]) + u_offset_i);
            row[x + 1] = clamp_u8(static_cast<int>(row[x + 1]) + v_offset_i);
        }
    }
}

void nv12_to_rgb(const uint8_t* nv12, int width, int height, int stride,
                 std::vector<uint8_t>& rgb)
{
    if (stride <= 0) {
        stride = width;
    }

    rgb.resize(static_cast<size_t>(width) * height * 3);
    const uint8_t* y_plane = nv12;
    const uint8_t* uv_plane = nv12 + static_cast<size_t>(stride) * height;

    for (int y = 0; y < height; ++y) {
        const uint8_t* y_row = y_plane + static_cast<size_t>(y) * stride;
        const uint8_t* uv_row = uv_plane + static_cast<size_t>(y / 2) * stride;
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

std::vector<uint8_t> encode_jpeg_from_nv12(const uint8_t* nv12, int width, int height,
                                           int stride, int quality)
{
    std::vector<uint8_t> rgb;
    nv12_to_rgb(nv12, width, height, stride, rgb);

    std::vector<uint8_t> jpeg;
    const int clamped_quality = std::max(30, std::min(95, quality));

    jpeg_compress_struct cinfo{};
    jpeg_error_mgr jerr{};
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);

    VectorJpegDestination dest{};
    dest.out = &jpeg;
    dest.pub.init_destination = [](j_compress_ptr cinfo_ptr) {
        auto* dst = reinterpret_cast<VectorJpegDestination*>(cinfo_ptr->dest);
        dst->pub.next_output_byte = dst->buffer;
        dst->pub.free_in_buffer = kJpegBufferSize;
    };
    dest.pub.empty_output_buffer = [](j_compress_ptr cinfo_ptr) -> boolean {
        auto* dst = reinterpret_cast<VectorJpegDestination*>(cinfo_ptr->dest);
        dst->out->insert(dst->out->end(), dst->buffer, dst->buffer + kJpegBufferSize);
        dst->pub.next_output_byte = dst->buffer;
        dst->pub.free_in_buffer = kJpegBufferSize;
        return TRUE;
    };
    dest.pub.term_destination = [](j_compress_ptr cinfo_ptr) {
        auto* dst = reinterpret_cast<VectorJpegDestination*>(cinfo_ptr->dest);
        const size_t used = kJpegBufferSize - dst->pub.free_in_buffer;
        dst->out->insert(dst->out->end(), dst->buffer, dst->buffer + used);
    };
    cinfo.dest = &dest.pub;

    cinfo.image_width = static_cast<JDIMENSION>(width);
    cinfo.image_height = static_cast<JDIMENSION>(height);
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, clamped_quality, TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    const int row_stride = width * 3;
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row = rgb.data() + static_cast<size_t>(cinfo.next_scanline) * row_stride;
        jpeg_write_scanlines(&cinfo, &row, 1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    return jpeg;
}

bool send_all(int fd, const void* data, size_t len)
{
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = send(fd, ptr + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

uint64_t steady_time_us()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

int align_up(int value, int alignment)
{
    return ((value + alignment - 1) / alignment) * alignment;
}

#ifdef USE_RKMPI
const char* h264_nalu_type_name(H264E_NALU_TYPE_E type)
{
    switch (type) {
    case H264E_NALU_BSLICE:
        return "B";
    case H264E_NALU_PSLICE:
        return "P";
    case H264E_NALU_ISLICE:
        return "I";
    case H264E_NALU_IDRSLICE:
        return "IDR";
    case H264E_NALU_SEI:
        return "SEI";
    case H264E_NALU_SPS:
        return "SPS";
    case H264E_NALU_PPS:
        return "PPS";
    default:
        return "UNKNOWN";
    }
}
#endif

std::string http_stream_header()
{
    return "HTTP/1.0 200 OK\r\n"
           "Server: luckfox-ai-security\r\n"
           "Cache-Control: no-cache\r\n"
           "Pragma: no-cache\r\n"
           "Connection: close\r\n"
           "Content-Type: multipart/x-mixed-replace;boundary=" + std::string(kBoundary) + "\r\n"
           "\r\n";
}

void discard_http_request(int fd)
{
    char buffer[512];
    recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
}

} // namespace

Streamer::Streamer(const StreamConfig& config)
    : config_(config)
{
}

Streamer::~Streamer()
{
    stop();
}

bool Streamer::start()
{
    if (running_.load()) {
        return true;
    }

    if (config_.backend == "rtsp" || config_.backend == "rkmpi" || config_.backend == "venc") {
        return start_rkmpi_rtsp();
    }

    listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        std::cerr << "MJPEG: socket() failed: " << std::strerror(errno) << '\n';
        return false;
    }

    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(static_cast<uint16_t>(config_.port));

    if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "MJPEG: bind(:" << config_.port << ") failed: "
                  << std::strerror(errno) << '\n';
        close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (listen(listen_fd_, 4) < 0) {
        std::cerr << "MJPEG: listen() failed: " << std::strerror(errno) << '\n';
        close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    const int flags = fcntl(listen_fd_, F_GETFL, 0);
    fcntl(listen_fd_, F_SETFL, flags | O_NONBLOCK);

    listen_port_ = config_.port;
    running_.store(true);
    server_thread_ = std::thread(&Streamer::server_loop, this);

    std::cout << "MJPEG server on http://0.0.0.0:" << config_.port << "/\n";
    std::cout << "VLC URL: http://<board-ip>:" << config_.port << "/\n";
    return true;
}

bool Streamer::has_clients()
{
    std::lock_guard<std::mutex> lk(clients_mutex_);
    return !clients_.empty();
}

void Streamer::push_frame(const uint8_t* nv12_data, int width, int height, int stride)
{
    if (!running_.load() || !nv12_data || width <= 0 || height <= 0) {
        return;
    }
    if (use_rkmpi_) {
        push_frame_rkmpi(nv12_data, width, height, stride);
        return;
    }
    if (!has_clients()) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const int fps = config_.fps > 0 ? config_.fps : 5;
    const auto min_interval = std::chrono::milliseconds(1000 / fps);
    if (last_push_time_.time_since_epoch().count() != 0 &&
        now - last_push_time_ < min_interval) {
        return;
    }
    last_push_time_ = now;

    std::vector<uint8_t> jpeg = encode_jpeg_from_nv12(nv12_data, width, height,
                                                      stride > 0 ? stride : width,
                                                      config_.quality);
    if (jpeg.empty()) {
        std::cerr << "MJPEG: JPEG encode failed\n";
        return;
    }

    {
        std::lock_guard<std::mutex> lk(jpeg_mutex_);
        jpeg_buf_ = std::move(jpeg);
        jpeg_ready_ = true;
    }
    jpeg_cv_.notify_one();
}

void Streamer::server_loop()
{
    std::cout << "MJPEG server thread started\n";

    std::vector<uint8_t> last_jpeg;

    while (running_.load()) {
        accept_client();

        {
            std::unique_lock<std::mutex> lk(jpeg_mutex_);
            jpeg_cv_.wait_for(lk, std::chrono::milliseconds(100), [this] {
                return jpeg_ready_ || !running_.load();
            });
            if (!running_.load()) {
                break;
            }
            if (!jpeg_ready_) {
                continue;
            }
            last_jpeg = jpeg_buf_;
            jpeg_ready_ = false;
        }

        const std::string part_header =
            "--" + std::string(kBoundary) + "\r\n"
            "Content-Type: image/jpeg\r\n"
            "Content-Length: " + std::to_string(last_jpeg.size()) + "\r\n"
            "X-Timestamp: " + std::to_string(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count()) + "\r\n"
            "\r\n";

        const char crlf[] = "\r\n";

        std::lock_guard<std::mutex> lk(clients_mutex_);
        for (size_t i = 0; i < clients_.size();) {
            Client& client = clients_[i];
            bool ok = true;

            if (ok) {
                ok = send_all(client.fd, part_header.data(), part_header.size());
            }
            if (ok) {
                ok = send_all(client.fd, last_jpeg.data(), last_jpeg.size());
            }
            if (ok) {
                ok = send_all(client.fd, crlf, sizeof(crlf) - 1);
            }

            if (!ok) {
                close(client.fd);
                clients_.erase(clients_.begin() + static_cast<long>(i));
                std::cout << "MJPEG client disconnected (" << clients_.size()
                          << " remaining)\n";
            } else {
                ++i;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lk(clients_mutex_);
        for (auto& client : clients_) {
            close(client.fd);
        }
        clients_.clear();
    }

    std::cout << "MJPEG server thread stopped\n";
}

bool Streamer::accept_client()
{
    while (true) {
        sockaddr_in client_addr{};
        socklen_t addr_len = sizeof(client_addr);
        const int fd = accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_addr), &addr_len);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return false;
            }
            if (errno == EINTR) {
                continue;
            }
            return false;
        }

        int opt = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

        timeval timeout{};
        timeout.tv_sec = 2;
        timeout.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        discard_http_request(fd);

        const std::string header = http_stream_header();
        if (!send_all(fd, header.data(), header.size())) {
            close(fd);
            continue;
        }

        std::lock_guard<std::mutex> lk(clients_mutex_);
        clients_.push_back({fd, true});
        std::cout << "MJPEG client connected from " << inet_ntoa(client_addr.sin_addr)
                  << " (" << clients_.size() << " total)\n";
    }
}

void Streamer::stop()
{
    if (!running_.load()) {
        return;
    }

    if (use_rkmpi_) {
        stop_rkmpi();
        return;
    }

    running_.store(false);
    jpeg_cv_.notify_all();

    if (server_thread_.joinable()) {
        server_thread_.join();
    }

    if (listen_fd_ >= 0) {
        close(listen_fd_);
        listen_fd_ = -1;
    }

    std::cout << "MJPEG streamer stopped\n";
}

bool Streamer::start_rkmpi_rtsp()
{
#ifdef USE_RKMPI
    if (config_.port <= 0) {
        std::cerr << "RTSP: invalid port " << config_.port << '\n';
        return false;
    }

    const RK_S32 sys_ret = RK_MPI_SYS_Init();
    if (sys_ret == RK_SUCCESS) {
        rkmpi_sys_inited_ = true;
    } else if (sys_ret == RK_ERR_SYS_BUSY) {
        rkmpi_sys_inited_ = false;
        std::cout << "RTSP: RK_MPI_SYS already initialized, reusing existing system\n";
    } else {
        std::cerr << "RTSP: RK_MPI_SYS_Init failed: 0x" << std::hex << sys_ret << std::dec << '\n';
        return false;
    }

    rtsp_demo_ = create_rtsp_demo(config_.port);
    if (!rtsp_demo_) {
        std::cerr << "RTSP: create_rtsp_demo failed on port " << config_.port << '\n';
        stop_rkmpi();
        return false;
    }

    const std::string path = config_.path.empty() ? "/live/0" : config_.path;
    rtsp_session_ = rtsp_new_session(static_cast<rtsp_demo_handle>(rtsp_demo_), path.c_str());
    if (!rtsp_session_) {
        std::cerr << "RTSP: rtsp_new_session failed: " << path << '\n';
        stop_rkmpi();
        return false;
    }

    rtsp_set_video(static_cast<rtsp_session_handle>(rtsp_session_),
                   RTSP_CODEC_ID_VIDEO_H264, nullptr, 0);
    rtsp_sync_video_ts(static_cast<rtsp_session_handle>(rtsp_session_),
                       rtsp_get_reltime(), rtsp_get_ntptime());

    use_rkmpi_ = true;
    running_.store(true);

    std::cout << "RKMPI/VENC RTSP server on rtsp://0.0.0.0:" << config_.port
              << path << '\n';
    std::cout << "VLC URL: rtsp://<board-ip>:" << config_.port << path << '\n';
    return true;
#else
    std::cerr << "RTSP: RKMPI/VENC backend is not compiled in this build\n";
    return false;
#endif
}

bool Streamer::init_rkmpi_venc(int width, int height, int stride)
{
#ifdef USE_RKMPI
    if (rkmpi_venc_inited_) {
        return width == venc_width_ && height == venc_height_ && stride == venc_stride_;
    }

    venc_channel_ = config_.venc_channel >= 0 ? config_.venc_channel : 7;
    venc_width_ = width;
    venc_height_ = height;
    venc_stride_ = stride > 0 ? stride : width;
    // Match Rockit VI->VENC examples: NV12 chroma follows the visible height
    // (or 2-aligned height), not a 16-aligned software padding block.
    venc_vir_height_ = align_up(venc_height_, 2);
    last_frame_pts_ = 0;
    last_rtsp_ts_ = 0;
    encoded_frames_ = 0;
    rkmpi_push_attempts_ = 0;
    rkmpi_send_ok_ = 0;
    rkmpi_get_ok_ = 0;
    rkmpi_empty_packets_ = 0;
    rkmpi_get_failures_ = 0;
    rkmpi_tx_failures_ = 0;

    VENC_CHN_ATTR_S attr;
    std::memset(&attr, 0, sizeof(attr));
    attr.stVencAttr.enType = RK_VIDEO_ID_AVC;
    attr.stVencAttr.enPixelFormat = RK_FMT_YUV420SP;
    attr.stVencAttr.u32Profile = H264E_PROFILE_HIGH;
    attr.stVencAttr.u32PicWidth = static_cast<RK_U32>(venc_width_);
    attr.stVencAttr.u32PicHeight = static_cast<RK_U32>(venc_height_);
    attr.stVencAttr.u32VirWidth = static_cast<RK_U32>(venc_stride_);
    attr.stVencAttr.u32VirHeight = static_cast<RK_U32>(venc_vir_height_);
    attr.stVencAttr.u32StreamBufCnt = 4;
    attr.stVencAttr.u32BufSize = static_cast<RK_U32>(venc_stride_ * venc_vir_height_ * 3 / 2);
    attr.stVencAttr.enMirror = MIRROR_NONE;
    attr.stVencAttr.bByFrame = RK_TRUE;

    const int fps = config_.fps > 0 ? config_.fps : 5;
    const int requested_gop = config_.gop > 0 ? config_.gop : fps;
    // RV1106/Rockit 2024 rejects RK_MPI_VENC_RequestIDR and stalls on
    // SendFrameEx(IDR). Use all-intra GOP=1 so RTSP clients can join anytime.
    const int gop = 1;
    const int bitrate = config_.bitrate_kbps > 0 ? config_.bitrate_kbps : 1024;
    attr.stRcAttr.enRcMode = VENC_RC_MODE_H264CBR;
    attr.stRcAttr.stH264Cbr.u32BitRate = static_cast<RK_U32>(bitrate);
    attr.stRcAttr.stH264Cbr.u32Gop = static_cast<RK_U32>(gop);
    attr.stRcAttr.stH264Cbr.u32SrcFrameRateNum = static_cast<RK_U32>(fps);
    attr.stRcAttr.stH264Cbr.u32SrcFrameRateDen = 1;
    attr.stRcAttr.stH264Cbr.fr32DstFrameRateNum = static_cast<RK_U32>(fps);
    attr.stRcAttr.stH264Cbr.fr32DstFrameRateDen = 1;
    attr.stRcAttr.stH264Cbr.u32StatTime = 1;
    attr.stGopAttr.enGopMode = VENC_GOPMODE_NORMALP;

    RK_S32 ret = RK_MPI_VENC_CreateChn(venc_channel_, &attr);
    if (ret != RK_SUCCESS) {
        std::cerr << "RTSP: RK_MPI_VENC_CreateChn(" << venc_channel_
                  << ") failed: 0x" << std::hex << ret << std::dec << '\n';
        return false;
    }

    VENC_CHN_REF_BUF_SHARE_S share;
    std::memset(&share, 0, sizeof(share));
    share.bEnable = RK_TRUE;
    RK_MPI_VENC_SetChnRefBufShareAttr(venc_channel_, &share);

    VENC_RECV_PIC_PARAM_S recv_param;
    std::memset(&recv_param, 0, sizeof(recv_param));
    recv_param.s32RecvPicNum = -1;
    ret = RK_MPI_VENC_StartRecvFrame(venc_channel_, &recv_param);
    if (ret != RK_SUCCESS) {
        std::cerr << "RTSP: RK_MPI_VENC_StartRecvFrame failed: 0x"
                  << std::hex << ret << std::dec << '\n';
        RK_MPI_VENC_DestroyChn(venc_channel_);
        return false;
    }

    rkmpi_venc_inited_ = true;
    std::cout << "RKMPI/VENC H.264: chn=" << venc_channel_
              << " " << venc_width_ << "x" << venc_height_
              << " stride=" << venc_stride_
              << " vir_height=" << venc_vir_height_
              << " fps=" << fps
              << " bitrate=" << bitrate << "kbps"
              << " gop=" << gop
              << " requested_gop=" << requested_gop
              << " color_gamut=BT601"
              << " all_intra=1"
              << " fallback_wb_target_uv=" << kRtspTargetUMean << "," << kRtspTargetVMean
              << " fallback_wb_strength=" << kRtspUvCorrectionStrength << "\n";
    return true;
#else
    (void)width;
    (void)height;
    (void)stride;
    return false;
#endif
}

#ifdef USE_RKMPI
void Streamer::push_video_frame(const VIDEO_FRAME_INFO_S& video_frame)
{
    std::lock_guard<std::mutex> lk(encode_mutex_);
    if (!running_.load() || !rtsp_demo_ || !rtsp_session_) {
        return;
    }

    const VIDEO_FRAME_S& src = video_frame.stVFrame;
    const int width = static_cast<int>(src.u32Width);
    const int height = static_cast<int>(src.u32Height);
    const int frame_stride = src.u32VirWidth > 0
        ? static_cast<int>(src.u32VirWidth)
        : width;
    if (width <= 0 || height <= 0 || frame_stride <= 0 || !src.pMbBlk) {
        std::cerr << "RTSP: invalid native VI frame"
                  << " mb=" << src.pMbBlk
                  << " " << width << "x" << height
                  << " stride=" << frame_stride << '\n';
        return;
    }
    if (!init_rkmpi_venc(width, height, frame_stride)) {
        return;
    }

    ++rkmpi_push_attempts_;
    if (rkmpi_push_attempts_ == 1) {
        std::cout << "RTSP: direct VI frame path enabled"
                  << " vir_height=" << src.u32VirHeight
                  << " pixel_format=" << src.enPixelFormat
                  << " color_gamut=" << src.enColorGamut << '\n';
    }

    const int fps = config_.fps > 0 ? config_.fps : 5;
    RK_U64 pts = src.u64PTS > 0 ? src.u64PTS : steady_time_us();
    if (pts <= last_frame_pts_) {
        pts = last_frame_pts_ + static_cast<RK_U64>(1000000 / fps);
    }
    last_frame_pts_ = pts;

    const RK_S32 send_ret = RK_MPI_VENC_SendFrame(venc_channel_, &video_frame, 1000);
    if (send_ret != RK_SUCCESS) {
        std::cerr << "RTSP: RK_MPI_VENC_SendFrame(native) failed: 0x"
                  << std::hex << send_ret << std::dec << '\n';
        return;
    }
    ++rkmpi_send_ok_;

    VENC_PACK_S pack;
    VENC_STREAM_S stream;
    std::memset(&pack, 0, sizeof(pack));
    std::memset(&stream, 0, sizeof(stream));
    stream.pstPack = &pack;

    const RK_S32 get_ret = RK_MPI_VENC_GetStream(venc_channel_, &stream, 1000);
    if (get_ret == RK_SUCCESS) {
        ++rkmpi_get_ok_;
        void* data = RK_MPI_MB_Handle2VirAddr(stream.pstPack->pMbBlk);
        if (data && stream.pstPack->u32Len > 0) {
            uint64_t rtsp_ts = pts;
            if (rtsp_ts <= last_rtsp_ts_) {
                rtsp_ts = last_rtsp_ts_ + static_cast<uint64_t>(1000000 / fps);
            }
            last_rtsp_ts_ = rtsp_ts;
            const H264E_NALU_TYPE_E nalu_type = stream.pstPack->DataType.enH264EType;
            const int tx_ret = rtsp_tx_video(static_cast<rtsp_session_handle>(rtsp_session_),
                                             static_cast<const uint8_t*>(data),
                                             static_cast<int>(stream.pstPack->u32Len),
                                             rtsp_ts);
            if (tx_ret < 0) {
                ++rkmpi_tx_failures_;
                std::cerr << "RTSP: rtsp_tx_video failed: ret=" << tx_ret
                          << " tx_fail=" << rkmpi_tx_failures_
                          << " push=" << rkmpi_push_attempts_
                          << " encoded=" << encoded_frames_ << '\n';
            }
            rtsp_do_event(static_cast<rtsp_demo_handle>(rtsp_demo_));
            ++encoded_frames_;
            if (encoded_frames_ == 1 || encoded_frames_ % 150 == 0) {
                std::cout << "RTSP frame: encoded=" << encoded_frames_
                          << " seq=" << stream.u32Seq
                          << " nalu=" << h264_nalu_type_name(nalu_type)
                          << " len=" << stream.pstPack->u32Len
                          << " input_pts=" << pts
                          << " pack_pts=" << stream.pstPack->u64PTS
                          << " rtsp_ts=" << rtsp_ts << '\n';
            }
        } else {
            ++rkmpi_empty_packets_;
            if (rkmpi_empty_packets_ == 1 || rkmpi_empty_packets_ % 30 == 0) {
                std::cerr << "RTSP: empty VENC packet"
                          << " empty=" << rkmpi_empty_packets_
                          << " push=" << rkmpi_push_attempts_
                          << " send_ok=" << rkmpi_send_ok_
                          << " get_ok=" << rkmpi_get_ok_
                          << " encoded=" << encoded_frames_
                          << " data=" << data
                          << " len=" << stream.pstPack->u32Len << '\n';
            }
        }
        RK_MPI_VENC_ReleaseStream(venc_channel_, &stream);
    } else {
        ++rkmpi_get_failures_;
        std::cerr << "RTSP: RK_MPI_VENC_GetStream timeout/fail: 0x"
                  << std::hex << get_ret << std::dec << '\n';
        rtsp_do_event(static_cast<rtsp_demo_handle>(rtsp_demo_));
    }

    if (rkmpi_push_attempts_ == 1 || rkmpi_push_attempts_ % 150 == 0 ||
        (encoded_frames_ <= 2 && rkmpi_push_attempts_ <= 5)) {
        std::cout << "RTSP stats: push=" << rkmpi_push_attempts_
                  << " send_ok=" << rkmpi_send_ok_
                  << " get_ok=" << rkmpi_get_ok_
                  << " tx=" << encoded_frames_
                  << " empty=" << rkmpi_empty_packets_
                  << " get_fail=" << rkmpi_get_failures_
                  << " tx_fail=" << rkmpi_tx_failures_ << '\n';
    }
}
#endif

void Streamer::push_frame_rkmpi(const uint8_t* nv12_data, int width, int height, int stride)
{
#ifdef USE_RKMPI
    std::lock_guard<std::mutex> lk(encode_mutex_);
    if (!running_.load() || !rtsp_demo_ || !rtsp_session_) {
        return;
    }

    const int fps = config_.fps > 0 ? config_.fps : 5;

    const int frame_stride = stride > 0 ? stride : width;
    if (!init_rkmpi_venc(width, height, frame_stride)) {
        return;
    }
    ++rkmpi_push_attempts_;

    const size_t frame_size = static_cast<size_t>(frame_stride) * venc_vir_height_ * 3 / 2;
    MB_BLK mb = nullptr;
    RK_S32 ret = RK_MPI_SYS_MmzAlloc(&mb, nullptr, nullptr, static_cast<RK_U32>(frame_size));
    if (ret != RK_SUCCESS || !mb) {
        std::cerr << "RTSP: RK_MPI_SYS_MmzAlloc failed: 0x"
                  << std::hex << ret << std::dec << '\n';
        return;
    }

    void* dst = RK_MPI_MB_Handle2VirAddr(mb);
    if (!dst) {
        std::cerr << "RTSP: RK_MPI_MB_Handle2VirAddr failed\n";
        RK_MPI_SYS_Free(mb);
        return;
    }
    auto* dst_u8 = static_cast<uint8_t*>(dst);
    std::memset(dst_u8, 0, frame_size);

    const int src_stride = stride > 0 ? stride : width;
    const int copy_bytes = std::min(width, std::min(src_stride, frame_stride));
    const uint8_t* src_y = nv12_data;
    const uint8_t* src_uv = nv12_data + static_cast<size_t>(src_stride) * height;
    uint8_t* dst_y = dst_u8;
    uint8_t* dst_uv = dst_u8 + static_cast<size_t>(frame_stride) * venc_vir_height_;
    for (int y = 0; y < height; ++y) {
        std::memcpy(dst_y + static_cast<size_t>(y) * frame_stride,
                    src_y + static_cast<size_t>(y) * src_stride,
                    static_cast<size_t>(copy_bytes));
    }
    for (int y = 0; y < height / 2; ++y) {
        std::memcpy(dst_uv + static_cast<size_t>(y) * frame_stride,
                    src_uv + static_cast<size_t>(y) * src_stride,
                    static_cast<size_t>(copy_bytes));
    }
    const bool log_chroma = rkmpi_push_attempts_ == 1 || rkmpi_push_attempts_ % 150 == 0;
    const ChromaStats chroma_before = log_chroma
        ? measure_chroma_plane(dst_uv, width, height, frame_stride)
        : ChromaStats{};
    correct_nv12_chroma_plane(dst_uv, width, height, frame_stride, kRtspUvCorrectionStrength);
    const ChromaStats chroma_after = log_chroma
        ? measure_chroma_plane(dst_uv, width, height, frame_stride)
        : ChromaStats{};
    if (log_chroma) {
        std::cout << std::fixed << std::setprecision(2)
                  << "RTSP chroma: push=" << rkmpi_push_attempts_
                  << " even=" << chroma_before.even_mean
                  << " odd=" << chroma_before.odd_mean
                  << " -> even=" << chroma_after.even_mean
                  << " odd=" << chroma_after.odd_mean
                  << " target_u=" << kRtspTargetUMean
                  << " target_v=" << kRtspTargetVMean
                  << " strength=" << kRtspUvCorrectionStrength
                  << std::defaultfloat << std::endl;
    }
    RK_MPI_SYS_MmzFlushCache(mb, RK_FALSE);

    VIDEO_FRAME_INFO_S frame;
    std::memset(&frame, 0, sizeof(frame));
    frame.stVFrame.pMbBlk = mb;
    frame.stVFrame.u32Width = static_cast<RK_U32>(width);
    frame.stVFrame.u32Height = static_cast<RK_U32>(height);
    frame.stVFrame.u32VirWidth = static_cast<RK_U32>(frame_stride);
    frame.stVFrame.u32VirHeight = static_cast<RK_U32>(venc_vir_height_);
    frame.stVFrame.enField = VIDEO_FIELD_FRAME;
    frame.stVFrame.enPixelFormat = RK_FMT_YUV420SP;
    frame.stVFrame.enVideoFormat = VIDEO_FORMAT_LINEAR;
    frame.stVFrame.enCompressMode = COMPRESS_MODE_NONE;
    frame.stVFrame.enDynamicRange = DYNAMIC_RANGE_SDR8;
    frame.stVFrame.enColorGamut = COLOR_GAMUT_BT601;
    frame.stVFrame.u32TimeRef = static_cast<RK_U32>(rkmpi_push_attempts_);
    RK_U64 pts = steady_time_us();
    if (pts <= last_frame_pts_) {
        pts = last_frame_pts_ + static_cast<RK_U64>(1000000 / fps);
    }
    last_frame_pts_ = pts;
    frame.stVFrame.u64PTS = pts;

    ret = RK_MPI_VENC_SendFrame(venc_channel_, &frame, 1000);
    if (ret != RK_SUCCESS) {
        std::cerr << "RTSP: RK_MPI_VENC_SendFrame failed: 0x"
                  << std::hex << ret << std::dec << '\n';
        RK_MPI_SYS_Free(mb);
        return;
    }
    ++rkmpi_send_ok_;

    VENC_PACK_S pack;
    VENC_STREAM_S stream;
    std::memset(&pack, 0, sizeof(pack));
    std::memset(&stream, 0, sizeof(stream));
    stream.pstPack = &pack;

    ret = RK_MPI_VENC_GetStream(venc_channel_, &stream, 1000);
    if (ret == RK_SUCCESS) {
        ++rkmpi_get_ok_;
        void* data = RK_MPI_MB_Handle2VirAddr(stream.pstPack->pMbBlk);
        if (data && stream.pstPack->u32Len > 0) {
            uint64_t rtsp_ts = pts;
            if (rtsp_ts <= last_rtsp_ts_) {
                rtsp_ts = last_rtsp_ts_ + static_cast<uint64_t>(1000000 / fps);
            }
            last_rtsp_ts_ = rtsp_ts;
            const H264E_NALU_TYPE_E nalu_type = stream.pstPack->DataType.enH264EType;
            const int tx_ret = rtsp_tx_video(static_cast<rtsp_session_handle>(rtsp_session_),
                                             static_cast<const uint8_t*>(data),
                                             static_cast<int>(stream.pstPack->u32Len),
                                             rtsp_ts);
            if (tx_ret < 0) {
                ++rkmpi_tx_failures_;
                std::cerr << "RTSP: rtsp_tx_video failed: ret=" << tx_ret
                          << " tx_fail=" << rkmpi_tx_failures_
                          << " push=" << rkmpi_push_attempts_
                          << " encoded=" << encoded_frames_ << '\n';
            }
            rtsp_do_event(static_cast<rtsp_demo_handle>(rtsp_demo_));
            ++encoded_frames_;
            if (encoded_frames_ == 1 || encoded_frames_ % 150 == 0) {
                std::cout << "RTSP frame: encoded=" << encoded_frames_
                          << " seq=" << stream.u32Seq
                          << " nalu=" << h264_nalu_type_name(nalu_type)
                          << " len=" << stream.pstPack->u32Len
                          << " input_pts=" << pts
                          << " pack_pts=" << stream.pstPack->u64PTS
                          << " rtsp_ts=" << rtsp_ts << '\n';
            }
        } else {
            ++rkmpi_empty_packets_;
            if (rkmpi_empty_packets_ == 1 || rkmpi_empty_packets_ % 30 == 0) {
                std::cerr << "RTSP: empty VENC packet"
                          << " empty=" << rkmpi_empty_packets_
                          << " push=" << rkmpi_push_attempts_
                          << " send_ok=" << rkmpi_send_ok_
                          << " get_ok=" << rkmpi_get_ok_
                          << " encoded=" << encoded_frames_
                          << " data=" << data
                          << " len=" << stream.pstPack->u32Len << '\n';
            }
        }
        RK_MPI_VENC_ReleaseStream(venc_channel_, &stream);
    } else {
        ++rkmpi_get_failures_;
        std::cerr << "RTSP: RK_MPI_VENC_GetStream timeout/fail: 0x"
                  << std::hex << ret << std::dec << '\n';
        rtsp_do_event(static_cast<rtsp_demo_handle>(rtsp_demo_));
    }

    if (rkmpi_push_attempts_ == 1 || rkmpi_push_attempts_ % 150 == 0 ||
        (encoded_frames_ <= 2 && rkmpi_push_attempts_ <= 5)) {
        std::cout << "RTSP stats: push=" << rkmpi_push_attempts_
                  << " send_ok=" << rkmpi_send_ok_
                  << " get_ok=" << rkmpi_get_ok_
                  << " tx=" << encoded_frames_
                  << " empty=" << rkmpi_empty_packets_
                  << " get_fail=" << rkmpi_get_failures_
                  << " tx_fail=" << rkmpi_tx_failures_ << '\n';
    }

    RK_MPI_SYS_Free(mb);
#else
    (void)nv12_data;
    (void)width;
    (void)height;
    (void)stride;
#endif
}

void Streamer::stop_rkmpi()
{
#ifdef USE_RKMPI
    running_.store(false);

    if (rkmpi_venc_inited_) {
        RK_MPI_VENC_StopRecvFrame(venc_channel_);
        RK_MPI_VENC_DestroyChn(venc_channel_);
        rkmpi_venc_inited_ = false;
    }
    venc_width_ = 0;
    venc_height_ = 0;
    venc_stride_ = 0;
    venc_vir_height_ = 0;
    last_frame_pts_ = 0;
    last_rtsp_ts_ = 0;
    encoded_frames_ = 0;
    rkmpi_push_attempts_ = 0;
    rkmpi_send_ok_ = 0;
    rkmpi_get_ok_ = 0;
    rkmpi_empty_packets_ = 0;
    rkmpi_get_failures_ = 0;
    rkmpi_tx_failures_ = 0;
    if (rtsp_session_) {
        rtsp_del_session(static_cast<rtsp_session_handle>(rtsp_session_));
        rtsp_session_ = nullptr;
    }
    if (rtsp_demo_) {
        rtsp_del_demo(static_cast<rtsp_demo_handle>(rtsp_demo_));
        rtsp_demo_ = nullptr;
    }
    if (rkmpi_sys_inited_) {
        RK_MPI_SYS_Exit();
        rkmpi_sys_inited_ = false;
    }
    use_rkmpi_ = false;
    std::cout << "RKMPI/VENC RTSP streamer stopped\n";
#endif
}
