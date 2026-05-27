#include "alarm.hpp"

#include <iostream>
#include <utility>

AlarmManager::AlarmManager(AlarmConfig config)
    : config_(std::move(config))
{
}

void AlarmManager::handle_event(const std::string& source_image, const std::vector<Detection>& detections)
{
    if (detections.empty()) {
        std::cout << "no alarm event" << '\n';
        return;
    }

    if (config_.enable_save_image) {
        save_event_image(source_image);
    }

    if (config_.enable_gpio) {
        trigger_gpio();
    }

    if (config_.enable_mqtt) {
        publish_mqtt(detections);
    }

    if (config_.enable_audio) {
        play_audio();
    }
}

void AlarmManager::save_event_image(const std::string& source_image)
{
    std::cout << "save alarm image placeholder: " << source_image << " -> " << config_.save_dir << '\n';
}

void AlarmManager::trigger_gpio()
{
    std::cout << "GPIO alarm placeholder: " << config_.gpio_chip << " line " << config_.gpio_line << '\n';
}

void AlarmManager::publish_mqtt(const std::vector<Detection>& detections)
{
    std::cout << "MQTT alarm placeholder: " << config_.mqtt_host << ':' << config_.mqtt_port;
    std::cout << " topic " << config_.mqtt_topic << " detections " << detections.size() << '\n';
}

void AlarmManager::play_audio()
{
    std::cout << "audio alarm placeholder: " << config_.audio_file << '\n';
}
