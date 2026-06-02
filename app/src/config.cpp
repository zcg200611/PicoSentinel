#include "config.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <stdexcept>
#include <string>

namespace {

std::string trim(const std::string& value)
{
    const auto first = std::find_if_not(value.begin(), value.end(), [](unsigned char ch) {
        return std::isspace(ch);
    });

    const auto last = std::find_if_not(value.rbegin(), value.rend(), [](unsigned char ch) {
        return std::isspace(ch);
    }).base();

    if (first >= last) {
        return {};
    }

    return std::string(first, last);
}

bool parse_bool(const std::string& value)
{
    const std::string normalized = trim(value);
    return normalized == "true" || normalized == "1" || normalized == "yes" || normalized == "on";
}

void apply_value(AppConfig& config, const std::string& section, const std::string& key, const std::string& value)
{
    if (section == "model") {
        if (key == "path") config.model.path = value;
        else if (key == "labels") config.model.labels = value;
        else if (key == "input_width") config.model.input_width = std::stoi(value);
        else if (key == "input_height") config.model.input_height = std::stoi(value);
        else if (key == "score_threshold") config.model.score_threshold = std::stof(value);
        else if (key == "nms_threshold") config.model.nms_threshold = std::stof(value);
    } else if (section == "input") {
        if (key == "mode") config.input.mode = value;
        else if (key == "image_path") config.input.image_path = value;
        else if (key == "camera_device") config.input.camera_device = value;
        else if (key == "camera_width") config.input.camera_width = std::stoi(value);
        else if (key == "camera_height") config.input.camera_height = std::stoi(value);
        else if (key == "camera_channel") config.input.camera_channel = std::stoi(value);
        else if (key == "camera_fps") config.input.camera_fps = std::stoi(value);
        else if (key == "iq_dir") config.input.iq_dir = value;
    } else if (section == "alarm") {
        if (key == "enable_save_image") config.alarm.enable_save_image = parse_bool(value);
        else if (key == "save_dir") config.alarm.save_dir = value;
        else if (key == "cooldown_seconds") config.alarm.cooldown_seconds = std::stoi(value);
        else if (key == "enable_gpio") config.alarm.enable_gpio = parse_bool(value);
        else if (key == "gpio_chip") config.alarm.gpio_chip = value;
        else if (key == "gpio_line") config.alarm.gpio_line = std::stoi(value);
        else if (key == "active_high") config.alarm.active_high = parse_bool(value);
        else if (key == "enable_mqtt") config.alarm.enable_mqtt = parse_bool(value);
        else if (key == "mqtt_host") config.alarm.mqtt_host = value;
        else if (key == "mqtt_port") config.alarm.mqtt_port = std::stoi(value);
        else if (key == "mqtt_topic") config.alarm.mqtt_topic = value;
        else if (key == "mqtt_client_id") config.alarm.mqtt_client_id = value;
    } else if (section == "alarm_audio") {
        if (key == "enable_audio") config.alarm.enable_audio = parse_bool(value);
        else if (key == "audio_file") config.alarm.audio_file = value;
    } else if (section == "log") {
        if (key == "level") config.log.level = value;
        else if (key == "max_file_mb") config.log.max_file_mb = std::stoi(value);
    } else if (section == "runtime") {
        if (key == "camera_max_frames") config.runtime.camera_max_frames = std::stoi(value);
        else if (key == "frame_interval_ms") config.runtime.frame_interval_ms = std::stoi(value);
        else if (key == "status_interval_frames") config.runtime.status_interval_frames = std::stoi(value);
        else if (key == "detect_interval_frames") config.runtime.detect_interval_frames = std::stoi(value);
        else if (key == "overlay_interval_frames") config.runtime.overlay_interval_frames = std::stoi(value);
        else if (key == "time_zone") config.runtime.time_zone = value;
    } else if (section == "stream") {
        if (key == "enabled") config.stream.enabled = parse_bool(value);
        else if (key == "backend") config.stream.backend = value;
        else if (key == "port") config.stream.port = std::stoi(value);
        else if (key == "path") config.stream.path = value;
        else if (key == "quality") config.stream.quality = std::stoi(value);
        else if (key == "fps") config.stream.fps = std::stoi(value);
        else if (key == "bitrate_kbps") config.stream.bitrate_kbps = std::stoi(value);
        else if (key == "gop") config.stream.gop = std::stoi(value);
        else if (key == "venc_channel") config.stream.venc_channel = std::stoi(value);
    }
}

} // namespace

AppConfig load_config(const std::string& path)
{
    std::ifstream file(path);
    if (!file) {
        throw std::runtime_error("failed to open config file: " + path);
    }

    AppConfig config;
    std::string section;
    std::string line;

    while (std::getline(file, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') {
            continue;
        }

        if (line.front() == '[' && line.back() == ']') {
            section = trim(line.substr(1, line.size() - 2));
            continue;
        }

        const auto equal_pos = line.find('=');
        if (equal_pos == std::string::npos) {
            continue;
        }

        const std::string key = trim(line.substr(0, equal_pos));
        const std::string value = trim(line.substr(equal_pos + 1));
        apply_value(config, section, key, value);
    }

    return config;
}
