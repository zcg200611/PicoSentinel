// ============================================================================
// runtime.cpp — 主运行循环
//
// 本文件实现 SecurityTerminalApp 的主循环逻辑，串联整个 AI 检测 +
// 视频推流流程。每帧的处理顺序：
//
//   1. source.read() → 从相机获取一帧（VI 或 V4L2）
//   2. detector.detect() → 后台 NPU 推理（主循环不等待）
//   3. alarm.handle_event() → 推理完成后触发告警（GPIO/保存图片）
//   4. streamer.push() → 推流到 RTSP 客户端
//        推流路径分两种：
//          a. 直通路径：VI 原生帧 → Y 平面叠加 → VENC
//          b. 拷贝路径：NV12 copy → 画 HUD 框 → VENC（有 HUD，CPU 拷贝）
//
// 循环控制：
//   - SIGINT/SIGTERM 信号终止
//   - camera_max_frames 控制最大循环次数（0=无限）
//   - detect_interval_frames 控制推理频率（每 N 帧一次）
//
// FPS 计算：
//   从循环开始计时，用 processed_frames / elapsed_seconds 计算。
// ============================================================================

#include "runtime.hpp"

#include "alarm.hpp"
#include "detector.hpp"
#include "image_source.hpp"
#include "streamer.hpp"

#include <chrono>
#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <future>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>
#include <utility>

#ifdef USE_RKMPI
#include "rk_mpi_mb.h"
#include "rk_mpi_sys.h"
#endif

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

struct AsyncDetectionResult {
    int frame_index = 0;
    uint32_t sequence = 0;
    int width = 0;
    int height = 0;
    std::string source;
    double infer_ms = 0.0;
    std::vector<Detection> detections;
    std::vector<uint8_t> rgb;
};

void request_stop(int)
{
    g_stop_requested = 1;
}

bool is_detection_ready(std::future<AsyncDetectionResult>& pending_detection)
{
    return pending_detection.valid() &&
        pending_detection.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
}

void configure_time_zone(const std::string& time_zone)
{
    if (time_zone.empty()) {
        return;
    }
    setenv("TZ", time_zone.c_str(), 1);
    tzset();
}

AsyncDetectionResult run_detection_task(Detector& detector,
                                        std::vector<uint8_t> nv12,
                                        int width,
                                        int height,
                                        int stride,
                                        int frame_index,
                                        uint32_t sequence,
                                        std::string source)
{
    AsyncDetectionResult result;
    result.frame_index = frame_index;
    result.sequence = sequence;
    result.width = width;
    result.height = height;
    result.source = std::move(source);

    const auto infer_start = std::chrono::steady_clock::now();
    std::vector<uint8_t> rgb;
    convert_nv12_to_rgb(nv12.data(), width, height, stride, stride, rgb);
    result.detections = detector.detect_rgb(rgb.data(), width, height);
    result.rgb = std::move(rgb);
    const auto infer_end = std::chrono::steady_clock::now();
    result.infer_ms = std::chrono::duration<double, std::milli>(infer_end - infer_start).count();
    return result;
}

void consume_detection_result(const AsyncDetectionResult& result,
                              std::vector<Detection>& last_detections,
                              int& detected_frames,
                              int& alarm_frames,
                              double& last_infer_ms,
                              AlarmManager& alarm)
{
    last_detections = result.detections;
    last_infer_ms = result.infer_ms;
    ++detected_frames;
    alarm.handle_sample_frame(result.source, result.rgb.data(),
                              result.width, result.height,
                              result.frame_index, result.sequence);

    if (result.detections.empty()) {
        return;
    }

    ++alarm_frames;
    std::cout << "frame " << result.frame_index << ": detections="
              << result.detections.size() << " seq=" << result.sequence
              << " infer_ms=" << std::fixed << std::setprecision(2)
              << result.infer_ms << '\n';
    for (const auto& det : result.detections) {
        std::cout << "  " << det.label << " score=" << std::fixed << std::setprecision(6)
                  << det.score
                  << " box=(" << det.x << "," << det.y
                  << " " << det.width << "x" << det.height << ")\n";
    }
    alarm.handle_frame_event(result.source, result.detections, result.rgb.data(),
                             result.width, result.height, result.frame_index,
                             result.sequence);
}

std::string build_hud_text(double fps, size_t detection_count, int alarm_frames, bool show_wb)
{
    std::ostringstream hud;
    hud << std::fixed << std::setprecision(1)
        << "FPS:" << fps
        << " DET:" << detection_count
        << " ALM:" << alarm_frames;
    if (show_wb) {
        hud << " WB";
    }
    return hud.str();
}

std::string build_date_text()
{
    std::time_t now = std::time(nullptr);
    std::tm local_time{};
    localtime_r(&now, &local_time);

    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y.%m.%d %H:%M:%S", &local_time);
    return text;
}

int right_aligned_text_x(int width, const std::string& text, int scale, int margin)
{
    const int glyph_w = 3 * scale;
    const int advance = glyph_w + scale;
    const int bg_w = static_cast<int>(text.size()) * advance + scale;
    return std::max(margin, width - margin - bg_w + scale);
}

void draw_inference_overlay(uint8_t* nv12, int width, int height, int stride,
                            const std::vector<Detection>& detections,
                            const std::string& hud)
{
    if (!nv12 || width <= 0 || height <= 0 || stride <= 0) {
        return;
    }

    for (const auto& det : detections) {
        draw_rect_nv12(nv12, width, height, stride,
                       det.x, det.y, det.width, det.height, 255, 2);
        const int label_y = det.y >= 14 ? det.y - 12 : det.y + 3;
        draw_text_nv12(nv12, width, height, stride,
                       std::max(0, det.x), label_y, det.label, 235, 2);
    }
    draw_text_nv12(nv12, width, height, stride, 8, 8, hud, 235, 2);

    const std::string date_text = build_date_text();
    const int date_scale = 2;
    const int date_x = right_aligned_text_x(width, date_text, date_scale, 8);
    draw_text_nv12(nv12, width, height, stride, date_x, 8, date_text, 235, date_scale);
}

#ifdef USE_RKMPI
bool draw_native_inference_overlay(ImageFrame& frame,
                                   const std::vector<Detection>& detections,
                                   const std::string& hud)
{
    if (!frame.has_native_video_frame) {
        return false;
    }

    VIDEO_FRAME_S& video = frame.native_video_frame.stVFrame;
    uint8_t* nv12 = video.pMbBlk
        ? static_cast<uint8_t*>(RK_MPI_MB_Handle2VirAddr(video.pMbBlk))
        : static_cast<uint8_t*>(video.pVirAddr[0]);
    const int width = static_cast<int>(video.u32Width);
    const int height = static_cast<int>(video.u32Height);
    const int stride = video.u32VirWidth > 0
        ? static_cast<int>(video.u32VirWidth)
        : width;
    if (!nv12 || width <= 0 || height <= 0 || stride <= 0) {
        return false;
    }

    draw_inference_overlay(nv12, width, height, stride, detections, hud);
    if (video.pMbBlk) {
        const RK_S32 flush_ret = RK_MPI_SYS_MmzFlushCache(video.pMbBlk, RK_FALSE);
        if (flush_ret != RK_SUCCESS) {
            static bool logged_flush_failure = false;
            if (!logged_flush_failure) {
                std::cerr << "RKMPI/VI overlay: RK_MPI_SYS_MmzFlushCache failed: 0x"
                          << std::hex << flush_ret << std::dec << '\n';
                logged_flush_failure = true;
            }
        }
    }
    return true;
}
#endif

} // namespace

SecurityTerminalApp::SecurityTerminalApp(AppConfig config)
    : config_(std::move(config))
{
}

int SecurityTerminalApp::run()
{
    std::cout << "input mode: " << config_.input.mode << '\n';
    configure_time_zone(config_.runtime.time_zone);
    std::cout << "time zone: " << config_.runtime.time_zone << '\n';

    if (config_.input.mode == "image") {
        return run_image_mode();
    }

    if (config_.input.mode == "camera") {
        return run_camera_mode();
    }

    std::cerr << "unsupported input mode: " << config_.input.mode << '\n';
    return 1;
}

int SecurityTerminalApp::run_image_mode()
{
    Detector detector(config_.model);
    if (!detector.initialize()) {
        std::cerr << "failed to initialize detector" << '\n';
        return 1;
    }

    ImageSource source(config_.input);
    if (!source.open()) {
        return 1;
    }

    ImageFrame frame;
    if (!source.read(frame)) {
        std::cerr << "no image frame available" << '\n';
        source.close();
        return 1;
    }

    AlarmManager alarm(config_.alarm);
    const auto detections = detector.detect_image(frame.source);
    std::cout << "detections: " << detections.size() << " objects\n";
    for (const auto& det : detections) {
        std::cout << "  " << det.label << " score=" << std::fixed << std::setprecision(6)
                  << det.score
                  << " box=(" << det.x << "," << det.y
                  << " " << det.width << "x" << det.height << ")\n";
    }
    alarm.handle_event(frame.source, detections);

    source.close();
    return 0;
}

int SecurityTerminalApp::run_camera_mode()
{
    std::cout << "camera max frames: " << config_.runtime.camera_max_frames << '\n';
    std::cout << "frame interval ms: " << config_.runtime.frame_interval_ms << '\n';
    const int detect_interval = config_.runtime.detect_interval_frames > 0
        ? config_.runtime.detect_interval_frames
        : 1;
    std::cout << "detect interval frames: " << detect_interval << '\n';
    const int overlay_interval = config_.runtime.overlay_interval_frames > 0
        ? config_.runtime.overlay_interval_frames
        : 1;
    std::cout << "overlay interval frames: " << overlay_interval << '\n';

    g_stop_requested = 0;
    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);

    Detector detector(config_.model);
    if (!detector.initialize()) {
        std::cerr << "failed to initialize detector" << '\n';
        return 1;
    }

    ImageSource source(config_.input);
    if (!source.open()) {
        return 1;
    }

    // 启动 RTSP 推流（如果配置启用）
    Streamer streamer(config_.stream);
    if (config_.stream.enabled) {
        // 推流分辨率与摄像头采集分辨率一致
        if (!streamer.start()) {
            std::cerr << "streamer failed to start, continuing without stream\n";
        }
    }

    AlarmManager alarm(config_.alarm);
    const int max_frames = config_.runtime.camera_max_frames;
    const int status_interval = config_.runtime.status_interval_frames > 0
        ? config_.runtime.status_interval_frames
        : 10;

    int processed_frames = 0;
    int detected_frames = 0;
    int alarm_frames = 0;
    double last_infer_ms = 0.0;
    double loop_fps = 0.0;
    std::vector<Detection> last_detections;
    std::future<AsyncDetectionResult> pending_detection;
    const auto loop_start = std::chrono::steady_clock::now();

    for (int frame_index = 0;
         !g_stop_requested && (max_frames <= 0 || frame_index < max_frames);
         ++frame_index) {
        const auto frame_start = std::chrono::steady_clock::now();
        bool detection_completed_this_loop = false;
        if (is_detection_ready(pending_detection)) {
            const AsyncDetectionResult result = pending_detection.get();
            consume_detection_result(result, last_detections, detected_frames,
                                     alarm_frames, last_infer_ms, alarm);
            detection_completed_this_loop = true;
        }

        const bool submit_detection = (frame_index % detect_interval) == 0 &&
            !pending_detection.valid();

        ImageFrame frame;
        if (!source.read(frame, submit_detection)) {
            std::cout << "no camera frame available" << '\n';
            break;
        }

        if (submit_detection && frame.has_nv12()) {
            std::vector<uint8_t> nv12 = std::move(frame.nv12);
            const int detect_width = frame.width;
            const int detect_height = frame.height;
            const int detect_stride = frame.stride;
            const int detect_frame_index = frame_index;
            const uint32_t detect_sequence = frame.sequence;
            std::string detect_source = frame.source;
            pending_detection = std::async(std::launch::async,
                [&detector,
                 nv12 = std::move(nv12),
                 detect_width,
                 detect_height,
                 detect_stride,
                 detect_frame_index,
                 detect_sequence,
                 detect_source = std::move(detect_source)]() mutable {
                    return run_detection_task(detector, std::move(nv12), detect_width,
                                              detect_height, detect_stride, detect_frame_index,
                                              detect_sequence, std::move(detect_source));
                });
        }

        ++processed_frames;

        // ====================================================================
        // 推流到 RTSP 客户端
        //
        // 有两种推流路径，根据是否有原生 VI 帧自动选择：
        //
        // 路径 A：直通路径（当前选择）
        //   条件：frame.has_native_video_frame == true
        //   流程：VI 原生 VIDEO_FRAME_INFO_S → Y 平面叠加 → RK_MPI_VENC_SendFrame → RTSP
        //   特点：不走 NV12 copy/WB，UV 色度平面保持 ISP 原样输出
        //
        // 路径 B：拷贝 + HUD 路径
        //   条件：路径 A 不满足
        //   流程：NV12 copy → draw_rect（画框）→ draw_text（HUD）→
        //         push_frame_rkmpi（MMZ+WB）→ VENC → RTSP
        //   特点：有 CPU 拷贝，有 HUD 叠加，有软件 WB 修正
        // ====================================================================
        if (streamer.is_running()) {
            const bool rkmpi_backend = config_.stream.backend == "rtsp" ||
                config_.stream.backend == "rkmpi" ||
                config_.stream.backend == "venc";
            const bool draw_overlay_this_frame = overlay_interval <= 1 ||
                (frame_index % overlay_interval) == 0 ||
                detection_completed_this_loop;
#ifdef USE_RKMPI
            if (frame.has_native_video_frame &&
                rkmpi_backend) {
                // ---- 路径 A：VI 原生帧叠加后直送 VENC ----
                if (draw_overlay_this_frame) {
                    const std::string hud = build_hud_text(loop_fps, last_detections.size(),
                                                           alarm_frames, false);
                    (void)draw_native_inference_overlay(frame, last_detections, hud);
                }
                streamer.push_video_frame(frame.native_video_frame);
            } else
#endif
            {
            // ---- 路径 B：拷贝路径 + HUD 叠加 ----
            if (frame.has_nv12()) {
                if (draw_overlay_this_frame) {
                    const std::string hud = build_hud_text(loop_fps, last_detections.size(),
                                                           alarm_frames, rkmpi_backend);
                    draw_inference_overlay(frame.nv12.data(), frame.width, frame.height, frame.stride,
                                           last_detections, hud);
                }
                streamer.push_frame(frame.nv12.data(), frame.width, frame.height, frame.stride);
            }
            }
        }

        const auto status_now = std::chrono::steady_clock::now();
        const double elapsed_s = std::chrono::duration<double>(status_now - loop_start).count();
        loop_fps = elapsed_s > 0.0 ? processed_frames / elapsed_s : 0.0;
        const double detect_fps = elapsed_s > 0.0 ? detected_frames / elapsed_s : 0.0;
        const double infer_limit_fps = last_infer_ms > 0.0 ? 1000.0 / last_infer_ms : 0.0;
        const double frame_ms = std::chrono::duration<double, std::milli>(status_now - frame_start).count();
        if (processed_frames == 1 || processed_frames % status_interval == 0 ||
            detection_completed_this_loop) {
            std::cout << std::fixed << std::setprecision(2)
                      << "status: frames=" << processed_frames
                      << " detected=" << detected_frames
                      << " alarms=" << alarm_frames
                      << " fps=" << loop_fps
                      << " detect_fps=" << detect_fps
                      << " infer_ms=" << last_infer_ms
                      << " infer_limit_fps=" << infer_limit_fps
                      << " frame_ms=" << frame_ms
                      << '\n';
        }

        source.release(frame);

        if (config_.runtime.frame_interval_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(config_.runtime.frame_interval_ms));
        }
    }

    if (pending_detection.valid()) {
        const AsyncDetectionResult result = pending_detection.get();
        consume_detection_result(result, last_detections, detected_frames,
                                 alarm_frames, last_infer_ms, alarm);
    }

    source.close();
    streamer.stop();

    if (g_stop_requested) {
        std::cout << "camera loop stopped by signal\n";
    }
    std::cout << "camera loop finished: frames=" << processed_frames
              << " alarms=" << alarm_frames << '\n';
    return processed_frames > 0 || g_stop_requested ? 0 : 1;
}
