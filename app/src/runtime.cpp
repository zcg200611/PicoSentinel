// ============================================================================
// runtime.cpp — 主运行循环
//
// 本文件实现 SecurityTerminalApp 的主循环逻辑，串联整个 AI 检测 +
// 视频推流流程。每帧的处理顺序：
//
//   1. source.read() → 从相机获取一帧（VI 或 V4L2）
//   2. detector.detect() → NPU 推理（每隔 detect_interval 帧执行一次）
//   3. alarm.handle_event() → 告警处理（GPIO/保存图片）
//   4. streamer.push() → 推流到 RTSP 客户端
//        推流路径分两种：
//          a. 直通路径：VI 原生帧 → VENC（无 HUD，零拷贝，高性能）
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
#include <csignal>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>
#include <utility>

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void request_stop(int)
{
    g_stop_requested = 1;
}

} // namespace

SecurityTerminalApp::SecurityTerminalApp(AppConfig config)
    : config_(std::move(config))
{
}

int SecurityTerminalApp::run()
{
    std::cout << "input mode: " << config_.input.mode << '\n';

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
        std::cout << "  " << det.label << " score=" << det.score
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
    std::vector<Detection> last_detections;
    const auto loop_start = std::chrono::steady_clock::now();

    for (int frame_index = 0;
         !g_stop_requested && (max_frames <= 0 || frame_index < max_frames);
         ++frame_index) {
        const auto frame_start = std::chrono::steady_clock::now();
        const bool run_detection = (frame_index % detect_interval) == 0;

        ImageFrame frame;
        if (!source.read(frame, run_detection)) {
            std::cout << "no camera frame available" << '\n';
            break;
        }

        std::vector<Detection> detections;
        const auto infer_start = std::chrono::steady_clock::now();
        if (run_detection) {
            detections = frame.has_rgb()
                ? detector.detect_rgb(frame.rgb.data(), frame.width, frame.height)
                : detector.detect_image(frame.source);
            last_detections = detections;
            ++detected_frames;
        }
        const auto infer_end = std::chrono::steady_clock::now();

        ++processed_frames;
        const auto now = std::chrono::steady_clock::now();
        const double elapsed_s = std::chrono::duration<double>(now - loop_start).count();
        const double fps = elapsed_s > 0.0 ? processed_frames / elapsed_s : 0.0;
        const double detect_fps = elapsed_s > 0.0 ? detected_frames / elapsed_s : 0.0;
        if (run_detection && !detections.empty()) {
            ++alarm_frames;
            // 打印检测结果（每帧的检测框坐标、置信度、类别）
            std::cout << "frame " << frame_index << ": detections="
                      << detections.size() << " seq=" << frame.sequence << '\n';
            for (const auto& det : detections) {
                std::cout << "  " << det.label << " score=" << det.score
                          << " box=(" << det.x << "," << det.y
                          << " " << det.width << "x" << det.height << ")\n";
            }
            // 触发告警（GPIO 输出 + 保存图片）
            alarm.handle_event(frame.source, detections);

        }

        // ====================================================================
        // 推流到 RTSP 客户端
        //
        // 有两种推流路径，根据是否有原生 VI 帧自动选择：
        //
        // 路径 A：直通路径（当前选择）
        //   条件：frame.has_native_video_frame == true
        //   流程：VI 原生 VIDEO_FRAME_INFO_S → RK_MPI_VENC_SendFrame → RTSP
        //   特点：零 CPU 拷贝，无 HUD 叠加，低延迟，ISP 色彩原样传输
        //
        // 路径 B：拷贝 + HUD 路径
        //   条件：路径 A 不满足
        //   流程：NV12 copy → draw_rect（画框）→ draw_text（HUD）→
        //         push_frame_rkmpi（MMZ+WB）→ VENC → RTSP
        //   特点：有 CPU 拷贝，有 HUD 叠加，有软件 WB 修正
        //
        // 当 VI 路径可用时，优先走路径 A。后续可以扩展在 VI 路径上
        // 叠加 HUD（需要 RGA 或 VPSS 硬件叠加模块）。
        // ====================================================================
        if (streamer.is_running() && frame.has_nv12()) {
#ifdef USE_RKMPI
            if (frame.has_native_video_frame &&
                (config_.stream.backend == "rtsp" ||
                 config_.stream.backend == "rkmpi" ||
                 config_.stream.backend == "venc")) {
                // ---- 路径 A：VI 原生帧直送 VENC ----
                streamer.push_video_frame(frame.native_video_frame);
            } else
#endif
            {
            // ---- 路径 B：拷贝路径 + HUD 叠加 ----
            for (const auto& det : last_detections) {
                draw_rect_nv12(frame.nv12.data(), frame.width, frame.height, frame.stride,
                               det.x, det.y, det.width, det.height, 255, 2);
            }
            std::ostringstream hud;
            hud << std::fixed << std::setprecision(1)
                << "FPS:" << fps
                << " DET:" << last_detections.size()
                << " ALM:" << alarm_frames;
            if (config_.stream.backend == "rtsp" ||
                config_.stream.backend == "rkmpi" ||
                config_.stream.backend == "venc") {
                hud << " WB";
            }
            draw_text_nv12(frame.nv12.data(), frame.width, frame.height, frame.stride,
                           8, 8, hud.str(), 235, 2);
            streamer.push_frame(frame.nv12.data(), frame.width, frame.height, frame.stride);
            }
        }

        if (processed_frames == 1 || processed_frames % status_interval == 0 ||
            (run_detection && !detections.empty())) {
            const double infer_ms = std::chrono::duration<double, std::milli>(infer_end - infer_start).count();
            const double frame_ms = std::chrono::duration<double, std::milli>(now - frame_start).count();
            std::cout << std::fixed << std::setprecision(2)
                      << "status: frames=" << processed_frames
                      << " detected=" << detected_frames
                      << " alarms=" << alarm_frames
                      << " fps=" << fps
                      << " detect_fps=" << detect_fps
                      << " infer_ms=" << infer_ms
                      << " frame_ms=" << frame_ms
                      << '\n';
        }

        source.release(frame);

        if (config_.runtime.frame_interval_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(config_.runtime.frame_interval_ms));
        }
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
