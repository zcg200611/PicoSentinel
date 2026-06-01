#pragma once

#include "config.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#ifdef USE_RKMPI
#include "rk_comm_video.h"
#endif

// MJPEG over HTTP 推流器（纯软件实现，无 MPP/RTSP 依赖）
// VLC 播放地址: http://<板端IP>:<port>/
class Streamer {
public:
    explicit Streamer(const StreamConfig& config);
    ~Streamer();

    bool start();
    // 推送一帧 NV12 数据（线程安全），内部做 NV12→JPEG 编码
    void push_frame(const uint8_t* nv12_data, int width, int height, int stride = 0);
#ifdef USE_RKMPI
    void push_video_frame(const VIDEO_FRAME_INFO_S& frame);
#endif
    void stop();

    bool is_running() const { return running_.load(); }

private:
    struct Client {
        int fd;
        bool header_sent;
    };

    void server_loop();
    bool accept_client();
    bool has_clients();
    bool start_rkmpi_rtsp();
    bool init_rkmpi_venc(int width, int height, int stride);
    void push_frame_rkmpi(const uint8_t* nv12_data, int width, int height, int stride);
    void stop_rkmpi();

    StreamConfig config_;

    std::atomic<bool> running_{false};
    bool use_rkmpi_ = false;
    bool rkmpi_sys_inited_ = false;
    bool rkmpi_venc_inited_ = false;
    std::thread server_thread_;
    int listen_fd_ = -1;
    int listen_port_ = 0;
    int venc_channel_ = -1;
    int venc_width_ = 0;
    int venc_height_ = 0;
    int venc_stride_ = 0;
    int venc_vir_height_ = 0;
    uint64_t last_frame_pts_ = 0;
    uint64_t last_rtsp_ts_ = 0;
    uint64_t encoded_frames_ = 0;
    uint64_t rkmpi_push_attempts_ = 0;
    uint64_t rkmpi_send_ok_ = 0;
    uint64_t rkmpi_get_ok_ = 0;
    uint64_t rkmpi_empty_packets_ = 0;
    uint64_t rkmpi_get_failures_ = 0;
    uint64_t rkmpi_tx_failures_ = 0;
    void* rtsp_demo_ = nullptr;
    void* rtsp_session_ = nullptr;

    std::mutex clients_mutex_;
    std::vector<Client> clients_;
    std::mutex encode_mutex_;

    // JPEG 编码结果缓冲
    std::mutex jpeg_mutex_;
    std::vector<uint8_t> jpeg_buf_;
    std::condition_variable jpeg_cv_;
    bool jpeg_ready_ = false;
    std::chrono::steady_clock::time_point last_push_time_{};
};
