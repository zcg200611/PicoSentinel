#pragma once
/**
 * @file config.hpp
 * @brief 板端程序配置数据结构
 *
 * 所有配置项对应 config/app/security-terminal.ini 中的字段。
 * 通过 load_config() 从 ini 文件加载到各 struct 中。
 */

#include <string>

/** 模型配置 — RKNN 推理参数 */
struct ModelConfig {
    std::string path;               // RKNN 模型文件路径
    std::string labels;             // 标签文件路径
    int input_width = 320;          // 模型输入宽度（NPU 要求）
    int input_height = 320;         // 模型输入高度（NPU 要求）
    float score_threshold = 0.45f;  // 检测置信度阈值
    float nms_threshold = 0.45f;    // NMS 去重阈值
};

/** 输入配置 — 摄像头或图片文件 */
struct InputConfig {
    std::string mode = "image";         // 输入模式：image / camera
    std::string image_path;             // 图片模式下的输入文件路径
    std::string camera_device = "/dev/video0";  // 摄像头设备节点或 rkmpi
    int camera_width = 320;             // 采集宽度
    int camera_height = 320;            // 采集高度
    int camera_channel = 0;             // 摄像头通道号
    int camera_fps = 30;                // 采集帧率
    std::string iq_dir = "/etc/iqfiles"; // rkaiq 3A 校准文件目录
};

/** 告警配置 — 检测到目标后的响应行为 */
struct AlarmConfig {
    bool enable_save_image = true;  // 是否保存告警 JPEG
    std::string save_dir;           // 告警图片保存目录
    int cooldown_seconds = 3;       // 保存冷却（秒），避免刷爆 eMMC

    bool enable_sample_image = false;    // 是否保存训练采样 JPEG
    std::string sample_dir;              // 训练采样图片保存目录
    int sample_interval_seconds = 5;     // 采样间隔（秒）

    bool enable_gpio = false;       // 是否启用 GPIO 输出
    std::string gpio_chip = "/dev/gpiochip0";  // GPIO 芯片设备
    int gpio_line = 0;              // GPIO line offset
    bool active_high = true;        // 高电平有效

    bool enable_mqtt = false;       // 是否启用 MQTT 发布
    std::string mqtt_host;          // MQTT broker 地址
    int mqtt_port = 1883;           // MQTT broker 端口
    std::string mqtt_topic;         // MQTT 主题
    std::string mqtt_client_id;     // MQTT 客户端 ID
    std::string device_id = "luckfox-001";  // 设备标识

    bool enable_audio = false;      // 是否启用音频告警
    std::string audio_file;         // 音频文件路径
};

/** 日志配置 */
struct LogConfig {
    std::string level = "info";     // 日志级别
    int max_file_mb = 5;            // 单个日志文件最大大小（MB）
};

/** 推流配置 — RTSP / MJPEG */
struct StreamConfig {
    bool enabled = false;           // 是否启用推流
    std::string backend = "http";   // 推流后端：http / rtsp / rkmpi
    int port = 8080;                // 推流端口
    std::string path = "/live/0";   // 推流路径
    int quality = 60;               // MJPEG 质量
    int fps = 5;                    // 推流帧率
    int bitrate_kbps = 1024;        // H.264 码率
    int gop = 1;                    // H.264 GOP 大小（=1 全部 I 帧）
    int venc_channel = 7;           // VENC 硬件编码通道号
};

/** 运行时配置 */
struct RuntimeConfig {
    int camera_max_frames = 0;              // 最大运行帧数（0=无限）
    int frame_interval_ms = 200;            // 帧间隔（毫秒）
    int status_interval_frames = 10;        // 状态打印间隔（帧数）
    int detect_interval_frames = 1;         // 推理间隔（每 N 帧一次）
    int overlay_interval_frames = 1;        // HUD 叠加间隔（每 N 帧一次）
    std::string time_zone = "CST-8";        // 时区
};

/** 总配置 — 包含所有子配置 */
struct AppConfig {
    ModelConfig model;
    InputConfig input;
    AlarmConfig alarm;
    LogConfig log;
    RuntimeConfig runtime;
    StreamConfig stream;
};

/** 从 ini 配置文件加载所有配置项 */
AppConfig load_config(const std::string& path);
