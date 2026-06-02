#pragma once

#include "config.hpp"
#include "detector.hpp"

#include <string>
#include <chrono>
#include <cstdint>
#include <vector>

class AlarmManager {
public:
    explicit AlarmManager(AlarmConfig config);

    void handle_event(const std::string& source_image, const std::vector<Detection>& detections);
    void handle_frame_event(const std::string& source_image,
                            const std::vector<Detection>& detections,
                            const uint8_t* rgb_data,
                            int width,
                            int height,
                            int frame_index,
                            uint32_t sequence);

private:
    void save_event_image(const std::string& source_image);
    void save_event_image(const std::string& source_image,
                          const std::vector<Detection>& detections,
                          const uint8_t* rgb_data,
                          int width,
                          int height,
                          int frame_index,
                          uint32_t sequence);
    bool should_save_event();
    void trigger_gpio();
    void publish_mqtt(const std::vector<Detection>& detections);
    void play_audio();

    AlarmConfig config_;
    std::chrono::steady_clock::time_point last_save_time_{};
    bool has_last_save_time_ = false;
};
