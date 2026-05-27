#pragma once

#include "config.hpp"
#include "detector.hpp"

#include <string>
#include <vector>

class AlarmManager {
public:
    explicit AlarmManager(AlarmConfig config);

    void handle_event(const std::string& source_image, const std::vector<Detection>& detections);

private:
    void save_event_image(const std::string& source_image);
    void trigger_gpio();
    void publish_mqtt(const std::vector<Detection>& detections);
    void play_audio();

    AlarmConfig config_;
};
