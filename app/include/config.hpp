#pragma once

#include <string>

struct ModelConfig {
    std::string path;
    std::string labels;
    int input_width = 320;
    int input_height = 320;
    float score_threshold = 0.45f;
    float nms_threshold = 0.45f;
};

struct InputConfig {
    std::string mode = "image";
    std::string image_path;
    std::string camera_device = "/dev/video0";
    int camera_width = 320;
    int camera_height = 320;
    int camera_channel = 0;
};

struct AlarmConfig {
    bool enable_save_image = true;
    std::string save_dir;
    int cooldown_seconds = 10;

    bool enable_gpio = false;
    std::string gpio_chip = "/dev/gpiochip0";
    int gpio_line = 0;
    bool active_high = true;

    bool enable_mqtt = false;
    std::string mqtt_host;
    int mqtt_port = 1883;
    std::string mqtt_topic;
    std::string mqtt_client_id;

    bool enable_audio = false;
    std::string audio_file;
};

struct LogConfig {
    std::string level = "info";
    int max_file_mb = 5;
};

struct RuntimeConfig {
    int camera_max_frames = 0;
    int frame_interval_ms = 200;
};

struct AppConfig {
    ModelConfig model;
    InputConfig input;
    AlarmConfig alarm;
    LogConfig log;
    RuntimeConfig runtime;
};

AppConfig load_config(const std::string& path);
