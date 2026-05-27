#include "runtime.hpp"

#include "alarm.hpp"
#include "detector.hpp"
#include "image_source.hpp"

#include <chrono>
#include <iostream>
#include <thread>
#include <utility>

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
    std::cout << "camera mode is a placeholder in this milestone" << '\n';
    std::cout << "camera max frames: " << config_.runtime.camera_max_frames << '\n';

    Detector detector(config_.model);
    if (!detector.initialize()) {
        std::cerr << "failed to initialize detector" << '\n';
        return 1;
    }

    ImageSource source(config_.input);
    if (!source.open()) {
        return 1;
    }

    const int max_frames = config_.runtime.camera_max_frames > 0 ? config_.runtime.camera_max_frames : 1;
    for (int frame_index = 0; frame_index < max_frames; ++frame_index) {
        ImageFrame frame;
        if (!source.read(frame)) {
            std::cout << "camera frame pipeline is not connected yet" << '\n';
            break;
        }

        const auto detections = detector.detect_image(frame.source);
        AlarmManager alarm(config_.alarm);
        alarm.handle_event(frame.source, detections);

        if (config_.runtime.frame_interval_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(config_.runtime.frame_interval_ms));
        }
    }

    source.close();
    return 0;
}
