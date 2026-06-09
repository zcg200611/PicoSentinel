#pragma once
/**
 * @file alarm.hpp
 * @brief 告警管理器 — 检测到目标后的处理入口
 *
 * 功能：
 *   - 告警事件触发（检测到目标时调用）
 *   - 告警图片保存（JPEG，带检测框和时间戳）
 *   - MQTT 消息发布（通过板端 TCP 直连 mosquitto）
 *   - GPIO 输出
 *   - 音频播放预留
 *
 * 使用方式（runtime.cpp 中）：
 *   AlarmManager alarm(config);
 *   alarm.handle_frame_event(source, detections, rgb, w, h, frame_idx, seq);
 */

#include "config.hpp"
#include "detector.hpp"

#include <string>
#include <chrono>
#include <cstdint>
#include <vector>

/**
 * AlarmManager — 告警事件处理总入口
 *
 * 提供两个入口：
 *   1. handle_event()       : 用于图片模式（image mode），不带帧序号
 *   2. handle_frame_event() : 用于摄像头模式（camera mode），带帧序号和 RGB 数据
 */
class AlarmManager {
public:
    explicit AlarmManager(AlarmConfig config);

    /** 图片模式入口：保存截图 + GPIO + MQTT + 音频 */
    void handle_event(const std::string& source_image, const std::vector<Detection>& detections);

    /** 摄像头帧模式入口：保存带检测框的 JPEG + GPIO + MQTT + 音频 */
    void handle_frame_event(const std::string& source_image,
                            const std::vector<Detection>& detections,
                            const uint8_t* rgb_data,
                            int width,
                            int height,
                            int frame_index,
                            uint32_t sequence);

    /** 保存摄像头域训练采样帧；不画框、不加水印 */
    void handle_sample_frame(const std::string& source_image,
                             const uint8_t* rgb_data,
                             int width,
                             int height,
                             int frame_index,
                             uint32_t sequence);

private:
    /** 按时间 + 帧号生成保存路径：event_{时间}_frame{序号}_seq{序号}.jpg */
    std::string save_event_image(const std::string& source_image);

    /** 在 RGB 数据上画检测框 → 时间戳 → 写 JPEG 文件 */
    void save_event_image(const std::string& source_image,
                          const std::vector<Detection>& detections,
                          const uint8_t* rgb_data,
                          int width,
                          int height,
                          int frame_index,
                          uint32_t sequence);

    /** 检查是否需要保存（cooldown_seconds 冷却检查）*/
    bool should_save_event();

    /** 检查是否需要保存训练采样帧 */
    bool should_save_sample();

    /** GPIO 告警输出：按 active_high 输出短脉冲 */
    void trigger_gpio();

    /**
     * MQTT 发布
     *
     * 通过 TCP 直连 mosquitto broker（不依赖 MQTT C 库），
     * 手动构建 MQTT 3.1.1 CONNECT/PUBLISH/DISCONNECT 报文。
     * 每条 detection 发送一条独立 JSON。
     */
    void publish_mqtt(const std::vector<Detection>& detections,
                      int frame_index = 0,
                      uint32_t sequence = 0,
                      const std::string& image_path = {});

    /** 音频播放（当前为占位，仅打印日志）*/
    void play_audio();

    AlarmConfig config_;                        // 告警配置（保存路径、MQTT 地址等）
    std::chrono::steady_clock::time_point last_save_time_{};  // 上次保存时间（用于冷却）
    bool has_last_save_time_ = false;           // 是否有上次保存时间
    std::chrono::steady_clock::time_point last_sample_time_{};  // 上次训练采样时间
    bool has_last_sample_time_ = false;         // 是否有上次训练采样时间
    std::string last_saved_image_path_;          // 上次保存的文件路径（MQTT 消息中引用）
};
