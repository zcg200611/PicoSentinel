/**
 * @file alarm.cpp
 * @brief 告警管理实现 — 检测结果的后处理
 *
 * 本文件负责检测到目标后的所有反应动作：
 *   1. 保存告警 JPEG 图片（带检测框和时间戳水印）
 *   2. 通过 TCP 直连发送 MQTT 消息到 mosquitto broker
 *   3. GPIO 输出
 *   4. 音频播放（预留占位）
 *
 * MQTT 实现说明：
 *   不依赖任何 MQTT 客户端库，直接通过 TCP socket 构建 MQTT 3.1.1 报文。
 *   每次发布流程：TCP 连接 → CONNECT → CONNACK → PUBLISH(QoS0) → DISCONNECT → 断开
 *   简单可靠，适合板端资源受限场景。
 */

#include "alarm.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <fcntl.h>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>

#include <arpa/inet.h>
#include <linux/gpio.h>
#include <netdb.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <jpeglib.h>

namespace {

// ============================================================
// 工具函数（匿名命名空间）
// ============================================================

/**
 * 递归创建目录（类似 mkdir -p）
 * 逐级检查并创建，忽略已存在的目录。
 */
bool ensure_directory(const std::string& path)
{
    if (path.empty()) {
        return false;
    }

    size_t pos = 0;
    while (pos < path.size()) {
        pos = path.find('/', pos + 1);
        std::string current = path.substr(0, pos);
        while (current.size() > 1 && current.back() == '/') {
            current.pop_back();
        }
        if (current.empty() || current == "/") {
            if (pos == std::string::npos) {
                break;
            }
            continue;
        }
        if (::mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
            std::cerr << "failed to create event directory: " << current
                      << " error=" << std::strerror(errno) << '\n';
            return false;
        }
        if (pos == std::string::npos) {
            break;
        }
    }
    return true;
}

/**
 * 生成事件时间戳字符串（不含分隔符），用于文件名。
 * 格式：YYYYMMDD_HHMMSS
 */
std::string event_timestamp()
{
    std::time_t now = std::time(nullptr);
    std::tm local_time{};
    localtime_r(&now, &local_time);

    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y%m%d_%H%M%S", &local_time);
    return text;
}

/**
 * 生成可读时间标签，用于图片上的水印。
 * 格式：YYYY.MM.DD HH:MM:SS
 */
std::string event_time_label()
{
    std::time_t now = std::time(nullptr);
    std::tm local_time{};
    localtime_r(&now, &local_time);

    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y.%m.%d %H:%M:%S", &local_time);
    return text;
}

/**
 * 生成 ISO8601 格式的时间字符串，用于 MQTT JSON payload。
 * 格式：YYYY-MM-DDTHH:MM:SS+HH:MM
 */
std::string event_time_iso8601()
{
    std::time_t now = std::time(nullptr);
    std::tm local_time{};
    localtime_r(&now, &local_time);

    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S%z", &local_time);
    std::string value = text;
    if (value.size() == 24) {
        value.insert(value.size() - 2, ":");
    }
    return value;
}

/**
 * 构建告警图片的保存路径。
 * 格式：{save_dir}/event_{时间戳}_frame{帧号}_seq{序号}.jpg
 */
std::string build_event_path(const std::string& save_dir, int frame_index, uint32_t sequence)
{
    std::ostringstream path;
    path << save_dir;
    if (!save_dir.empty() && save_dir.back() != '/') {
        path << '/';
    }
    path << "event_" << event_timestamp()
         << "_frame" << frame_index
         << "_seq" << sequence
         << ".jpg";
    return path.str();
}

/**
 * 构建训练采样图片的保存路径。
 * 格式：{sample_dir}/sample_{时间戳}_frame{帧号}_seq{序号}.jpg
 */
std::string build_sample_path(const std::string& sample_dir, int frame_index, uint32_t sequence)
{
    std::ostringstream path;
    path << sample_dir;
    if (!sample_dir.empty() && sample_dir.back() != '/') {
        path << '/';
    }
    path << "sample_" << event_timestamp()
         << "_frame" << frame_index
         << "_seq" << sequence
         << ".jpg";
    return path.str();
}

/**
 * JSON 字符串转义。
 * 将特殊字符（引号、反斜杠、控制字符等）转义为 JSON 安全形式。
 */
std::string json_escape(const std::string& value)
{
    std::ostringstream out;
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (ch < 0x20) {
                out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                    << static_cast<int>(ch) << std::dec << std::setfill(' ');
            } else {
                out << static_cast<char>(ch);
            }
            break;
        }
    }
    return out.str();
}

// ============================================================
// MQTT 报文构建与发送（纯 TCP Socket 实现 MQTT 3.1.1）
//
// 不依赖外部 MQTT 库，直接构建二进制报文：
//   - CONNECT（含 Client ID）
//   - CONNACK 验证
//   - PUBLISH（QoS 0，含 Topic 和 Payload）
//   - DISCONNECT
// ============================================================

/**
 * 将 UTF-8 字符串按 MQTT 协议编码写入 packet。
 * MQTT 字符串前缀为 2 字节大端长度 + UTF-8 数据。
 */
void append_utf8_string(std::vector<uint8_t>& packet, const std::string& value)
{
    const uint16_t len = static_cast<uint16_t>(value.size());
    packet.push_back(static_cast<uint8_t>((len >> 8) & 0xff));
    packet.push_back(static_cast<uint8_t>(len & 0xff));
    packet.insert(packet.end(), value.begin(), value.end());
}

/**
 * MQTT 剩余长度编码（Remaining Length）。
 * 使用可变长度编码（类似 UTF-8 的 continuation bit），
 * 每字节低 7 位为数据，最高位为是否还有后续字节。
 */
void append_remaining_length(std::vector<uint8_t>& packet, size_t length)
{
    do {
        uint8_t byte = static_cast<uint8_t>(length % 128);
        length /= 128;
        if (length > 0) {
            byte |= 0x80;
        }
        packet.push_back(byte);
    } while (length > 0);
}

/**
 * 向 fd 发送全部数据（循环发送直到完成或出错）。
 * 确保一次 publish 的所有字节都写入 socket。
 */
bool send_all(int fd, const std::vector<uint8_t>& data)
{
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t ret = ::send(fd, data.data() + sent, data.size() - sent, 0);
        if (ret <= 0) {
            return false;
        }
        sent += static_cast<size_t>(ret);
    }
    return true;
}

/**
 * TCP 连接（IPv4/IPv6 兼容）。
 * 使用 getaddrinfo 解析主机名，自动尝试所有地址族。
 * 超时由调用方的 SO_SNDTIMEO 控制。
 */
int connect_tcp(const std::string& host, int port)
{
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* results = nullptr;
    const std::string port_text = std::to_string(port);
    const int gai_ret = ::getaddrinfo(host.c_str(), port_text.c_str(), &hints, &results);
    if (gai_ret != 0) {
        std::cerr << "MQTT: getaddrinfo failed: " << host
                  << " error=" << gai_strerror(gai_ret) << '\n';
        return -1;
    }

    int fd = -1;
    for (addrinfo* item = results; item; item = item->ai_next) {
        fd = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (::connect(fd, item->ai_addr, item->ai_addrlen) == 0) {
            break;
        }
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(results);
    return fd;
}

/**
 * 构建 MQTT CONNECT 报文（MQTT 3.1.1）。
 *   - 协议名："MQTT"
 *   - 协议级别：4（3.1.1）
 *   - Clean Session
 *   - Keepalive：30 秒
 */
std::vector<uint8_t> build_mqtt_connect_packet(const std::string& client_id)
{
    std::vector<uint8_t> variable;
    append_utf8_string(variable, "MQTT");
    variable.push_back(4);      // MQTT 3.1.1 协议级别
    variable.push_back(0x02);   // 连接标志：Clean Session
    variable.push_back(0x00);   // Keepalive（高字节）
    variable.push_back(0x1e);   // Keepalive（低字节）= 30s
    append_utf8_string(variable, client_id);

    std::vector<uint8_t> packet;
    packet.push_back(0x10);     // CONNECT 固定头
    append_remaining_length(packet, variable.size());
    packet.insert(packet.end(), variable.begin(), variable.end());
    return packet;
}

/**
 * 构建 MQTT PUBLISH 报文（QoS 0，不保留）。
 *   - 固定头：0x30（PUBLISH QoS0）
 *   - Topic + Payload
 */
std::vector<uint8_t> build_mqtt_publish_packet(const std::string& topic,
                                               const std::string& payload)
{
    std::vector<uint8_t> variable;
    append_utf8_string(variable, topic);
    variable.insert(variable.end(), payload.begin(), payload.end());

    std::vector<uint8_t> packet;
    packet.push_back(0x30); // PUBLISH QoS0 固定头
    append_remaining_length(packet, variable.size());
    packet.insert(packet.end(), variable.begin(), variable.end());
    return packet;
}

/**
 * 完整的 MQTT QoS0 发布流程：
 *   1. TCP 连接
 *   2. 发送 CONNECT → 接收并验证 CONNACK
 *   3. 发送 PUBLISH
 *   4. 发送 DISCONNECT → 关闭连接
 *
 * 超时设置：收发各 3 秒（setsockopt SO_RCVTIMEO/SO_SNDTIMEO），
 * 避免 broker 异常时长时间阻塞。
 */
bool mqtt_publish_qos0(const AlarmConfig& config, const std::string& payload)
{
    if (config.mqtt_host.empty() || config.mqtt_topic.empty()) {
        std::cerr << "MQTT: host/topic is empty\n";
        return false;
    }

    const int fd = connect_tcp(config.mqtt_host, config.mqtt_port);
    if (fd < 0) {
        std::cerr << "MQTT: connect failed: " << config.mqtt_host
                  << ':' << config.mqtt_port << '\n';
        return false;
    }
    // 设置 3 秒收发超时，避免阻塞
    timeval timeout{};
    timeout.tv_sec = 3;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    const std::string client_id = config.mqtt_client_id.empty()
        ? "luckfox-ai-security"
        : config.mqtt_client_id;
    const auto connect_packet = build_mqtt_connect_packet(client_id);
    if (!send_all(fd, connect_packet)) {
        std::cerr << "MQTT: send CONNECT failed\n";
        ::close(fd);
        return false;
    }

    // 接收 CONNACK（固定 4 字节），验证 Session Present 和返回码
    uint8_t connack[4] = {};
    const ssize_t read_len = ::recv(fd, connack, sizeof(connack), MSG_WAITALL);
    if (read_len != static_cast<ssize_t>(sizeof(connack)) ||
        connack[0] != 0x20 || connack[1] != 0x02 || connack[3] != 0x00) {
        std::cerr << "MQTT: CONNACK failed";
        if (read_len == static_cast<ssize_t>(sizeof(connack))) {
            std::cerr << " code=" << static_cast<int>(connack[3]);
        }
        std::cerr << '\n';
        ::close(fd);
        return false;
    }

    const auto publish_packet = build_mqtt_publish_packet(config.mqtt_topic, payload);
    const bool sent = send_all(fd, publish_packet);
    // 发送 DISCONNECT 报文（0xE0 0x00），忽略发送结果
    const std::vector<uint8_t> disconnect_packet{0xe0, 0x00};
    (void)send_all(fd, disconnect_packet);
    ::close(fd);
    return sent;
}

// ============================================================
// RGB 图像绘制函数（用于告警图片的检测框和时间戳水印）
// ============================================================

/**
 * 设置 RGB 图像中的一个像素。
 * 边界检查：超出范围的坐标被忽略。
 */
void set_rgb_pixel(std::vector<uint8_t>& rgb, int width, int height,
                   int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
    if (x < 0 || y < 0 || x >= width || y >= height) {
        return;
    }
    const size_t offset = (static_cast<size_t>(y) * width + x) * 3;
    rgb[offset + 0] = r;
    rgb[offset + 1] = g;
    rgb[offset + 2] = b;
}

/**
 * 在 RGB 图像上填充一个实心矩形。
 * 用于文字背景和检测框绘制。
 */
void fill_rgb_rect(std::vector<uint8_t>& rgb, int width, int height,
                   int x, int y, int w, int h,
                   uint8_t r, uint8_t g, uint8_t b)
{
    const int x1 = std::max(0, x);
    const int y1 = std::max(0, y);
    const int x2 = std::min(width, x + w);
    const int y2 = std::min(height, y + h);
    if (x2 <= x1 || y2 <= y1) {
        return;
    }

    for (int py = y1; py < y2; ++py) {
        for (int px = x1; px < x2; ++px) {
            set_rgb_pixel(rgb, width, height, px, py, r, g, b);
        }
    }
}

// ============================================================
// 3×5 像素数字字模（用于时间戳水印）
// 每个字符用 3×5 的位图表示，'1'=前景，'0'=背景
// ============================================================
const char* glyph_3x5(char ch, int row)
{
    switch (ch) {
    case '0': { static const char* g[] = {"111", "101", "101", "101", "111"}; return g[row]; }
    case '1': { static const char* g[] = {"010", "110", "010", "010", "111"}; return g[row]; }
    case '2': { static const char* g[] = {"111", "001", "111", "100", "111"}; return g[row]; }
    case '3': { static const char* g[] = {"111", "001", "111", "001", "111"}; return g[row]; }
    case '4': { static const char* g[] = {"101", "101", "111", "001", "001"}; return g[row]; }
    case '5': { static const char* g[] = {"111", "100", "111", "001", "111"}; return g[row]; }
    case '6': { static const char* g[] = {"111", "100", "111", "101", "111"}; return g[row]; }
    case '7': { static const char* g[] = {"111", "001", "010", "010", "010"}; return g[row]; }
    case '8': { static const char* g[] = {"111", "101", "111", "101", "111"}; return g[row]; }
    case '9': { static const char* g[] = {"111", "101", "111", "001", "111"}; return g[row]; }
    case 'E': { static const char* g[] = {"111", "100", "110", "100", "111"}; return g[row]; }
    case 'F': { static const char* g[] = {"111", "100", "110", "100", "100"}; return g[row]; }
    case 'I': { static const char* g[] = {"111", "010", "010", "010", "111"}; return g[row]; }
    case 'K': { static const char* g[] = {"101", "101", "110", "101", "101"}; return g[row]; }
    case 'M': { static const char* g[] = {"101", "111", "111", "101", "101"}; return g[row]; }
    case 'N': { static const char* g[] = {"101", "111", "111", "111", "101"}; return g[row]; }
    case 'O': { static const char* g[] = {"111", "101", "101", "101", "111"}; return g[row]; }
    case 'P': { static const char* g[] = {"111", "101", "111", "100", "100"}; return g[row]; }
    case 'R': { static const char* g[] = {"110", "101", "110", "101", "101"}; return g[row]; }
    case 'S': { static const char* g[] = {"111", "100", "111", "001", "111"}; return g[row]; }
    case '.': { static const char* g[] = {"000", "000", "000", "000", "010"}; return g[row]; }
    case ':': { static const char* g[] = {"000", "010", "000", "010", "000"}; return g[row]; }
    default:  { static const char* g[] = {"000", "000", "000", "000", "000"}; return g[row]; }
    }
}

/** 计算一段文字在缩放后的像素宽度 */
int text_pixel_width(const std::string& text, int scale)
{
    const int glyph_w = 3 * scale;
    const int advance = glyph_w + scale;
    return static_cast<int>(text.size()) * advance + scale;
}

/**
 * 在 RGB 图像上绘制白色文字（深色前景）。
 * 先画浅灰背景，再画深色字体像素，确保在各种场景下可读。
 */
void draw_rgb_text(std::vector<uint8_t>& rgb, int width, int height,
                   int x, int y, const std::string& text, int scale)
{
    if (rgb.empty() || width <= 0 || height <= 0 || scale <= 0) {
        return;
    }

    const int glyph_h = 5 * scale;
    const int bg_w = text_pixel_width(text, scale);
    const int bg_h = glyph_h + 2 * scale;
    // 先画浅灰背景
    fill_rgb_rect(rgb, width, height, x - scale, y - scale, bg_w, bg_h, 245, 245, 245);

    // 逐字符绘制
    const int advance = 4 * scale;
    int cursor_x = x;
    for (char ch : text) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
        for (int row = 0; row < 5; ++row) {
            const char* bits = glyph_3x5(ch, row);
            for (int col = 0; col < 3; ++col) {
                if (bits[col] != '1') {
                    continue;
                }
                fill_rgb_rect(rgb, width, height,
                              cursor_x + col * scale, y + row * scale,
                              scale, scale, 16, 16, 16);
            }
        }
        cursor_x += advance;
    }
}

/** 在图像右上角绘制时间戳（供告警图片使用） */
void draw_event_timestamp(std::vector<uint8_t>& rgb, int width, int height)
{
    const std::string label = event_time_label();
    const int scale = 2;
    const int margin = 8;
    const int x = std::max(margin, width - margin - text_pixel_width(label, scale) + scale);
    draw_rgb_text(rgb, width, height, x, margin, label, scale);
}

/**
 * 在 RGB 图像上绘制红色矩形框（检测框）。
 * 边框厚度为 3 像素，确保在小分辨率下也能看清。
 * 用红色 (255, 32, 32) 表示告警。
 */
void draw_rgb_rect(std::vector<uint8_t>& rgb, int width, int height,
                   int x, int y, int w, int h)
{
    if (rgb.empty() || width <= 0 || height <= 0 || w <= 0 || h <= 0) {
        return;
    }

    const int x1 = std::max(0, x);
    const int y1 = std::max(0, y);
    const int x2 = std::min(width - 1, x + w - 1);
    const int y2 = std::min(height - 1, y + h - 1);
    if (x2 < x1 || y2 < y1) {
        return;
    }

    constexpr int kThickness = 3;  // 边框厚度
    for (int t = 0; t < kThickness; ++t) {
        const int top = std::min(y1 + t, y2);
        const int bottom = std::max(y2 - t, y1);
        for (int px = x1; px <= x2; ++px) {
            set_rgb_pixel(rgb, width, height, px, top, 255, 32, 32);
            set_rgb_pixel(rgb, width, height, px, bottom, 255, 32, 32);
        }
        const int left = std::min(x1 + t, x2);
        const int right = std::max(x2 - t, x1);
        for (int py = y1; py <= y2; ++py) {
            set_rgb_pixel(rgb, width, height, left, py, 255, 32, 32);
            set_rgb_pixel(rgb, width, height, right, py, 255, 32, 32);
        }
    }
}

/**
 * 将 RGB 数据编码为 JPEG 文件（使用 libjpeg）。
 * 质量范围 40~95，默认 85。
 * 这是告警图片保存的最后一步。
 */
bool write_rgb_jpeg(const std::string& path, const std::vector<uint8_t>& rgb,
                    int width, int height, int quality)
{
    if (rgb.size() < static_cast<size_t>(width) * height * 3 || width <= 0 || height <= 0) {
        return false;
    }

    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) {
        std::cerr << "failed to open event image: " << path
                  << " error=" << std::strerror(errno) << '\n';
        return false;
    }

    // libjpeg 压缩上下文初始化
    jpeg_compress_struct cinfo{};
    jpeg_error_mgr jerr{};
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);
    jpeg_stdio_dest(&cinfo, file);
    cinfo.image_width = static_cast<JDIMENSION>(width);
    cinfo.image_height = static_cast<JDIMENSION>(height);
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, std::max(40, std::min(95, quality)), TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    // 逐行写入（JPEG 要求按行扫描写入）
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row = const_cast<JSAMPROW>(
            rgb.data() + static_cast<size_t>(cinfo.next_scanline) * width * 3);
        jpeg_write_scanlines(&cinfo, &row, 1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    std::fclose(file);
    return true;
}

} // namespace

// ============================================================
// AlarmManager 公有接口实现
// ============================================================

AlarmManager::AlarmManager(AlarmConfig config)
    : config_(std::move(config))
{
}

/**
 * handle_event — 图片模式告警入口
 *
 * 接收检测结果，按配置依次执行：
 * 保存图片 → GPIO → MQTT → 音频。
 * 此版本用于单张图片输入模式（非摄像头实时模式）。
 */
void AlarmManager::handle_event(const std::string& source_image, const std::vector<Detection>& detections)
{
    if (detections.empty()) {
        std::cout << "no alarm event" << '\n';
        return;
    }

    std::string saved_path;
    if (config_.enable_save_image) {
        saved_path = save_event_image(source_image);
    }

    if (config_.enable_gpio) {
        trigger_gpio();
    }

    if (config_.enable_mqtt) {
        publish_mqtt(detections, 0, 0, saved_path);
    }

    if (config_.enable_audio) {
        play_audio();
    }
}

/**
 * handle_frame_event — 摄像头实时模式告警入口
 *
 * 与 handle_event 的区别：
 *   1. 使用 RGB 数据（实时帧的拷贝），在 RGB 上画检测框和时间戳
 *   2. 带 frame_index 和 sequence 序号，MQTT 消息中包含这些信息
 *   3. 保存的 JPEG 文件名包含帧号，方便与服务端数据对应
 */
void AlarmManager::handle_frame_event(const std::string& source_image,
                                      const std::vector<Detection>& detections,
                                      const uint8_t* rgb_data,
                                      int width,
                                      int height,
                                      int frame_index,
                                      uint32_t sequence)
{
    if (detections.empty()) {
        std::cout << "no alarm event" << '\n';
        return;
    }

    std::string saved_path;
    if (config_.enable_save_image) {
        save_event_image(source_image, detections, rgb_data, width, height, frame_index, sequence);
        saved_path = last_saved_image_path_;
    }

    if (config_.enable_gpio) {
        trigger_gpio();
    }

    if (config_.enable_mqtt) {
        publish_mqtt(detections, frame_index, sequence, saved_path);
    }

    if (config_.enable_audio) {
        play_audio();
    }
}

void AlarmManager::handle_sample_frame(const std::string& source_image,
                                       const uint8_t* rgb_data,
                                       int width,
                                       int height,
                                       int frame_index,
                                       uint32_t sequence)
{
    if (!config_.enable_sample_image) {
        return;
    }
    if (!should_save_sample()) {
        return;
    }
    if (!rgb_data || width <= 0 || height <= 0) {
        std::cerr << "skip sample image save: invalid RGB frame from "
                  << source_image << '\n';
        return;
    }
    if (!ensure_directory(config_.sample_dir)) {
        return;
    }

    std::vector<uint8_t> frame(rgb_data, rgb_data + static_cast<size_t>(width) * height * 3);
    const std::string output_path = build_sample_path(config_.sample_dir, frame_index, sequence);
    if (write_rgb_jpeg(output_path, frame, width, height, 90)) {
        last_sample_time_ = std::chrono::steady_clock::now();
        has_last_sample_time_ = true;
        std::cout << "saved sample image: " << output_path
                  << " size=" << width << "x" << height << '\n';
    }
}

// ============================================================
// 告警图片保存
// ============================================================

/**
 * 保存原始图片（直接拷贝，不画框）。
 * 用于图片模式的告警保存。
 */
std::string AlarmManager::save_event_image(const std::string& source_image)
{
    if (!should_save_event()) {
        return {};
    }
    if (!ensure_directory(config_.save_dir)) {
        return {};
    }

    const std::string output_path = build_event_path(config_.save_dir, 0, 0);
    std::ifstream input(source_image, std::ios::binary);
    std::ofstream output(output_path, std::ios::binary);
    if (!input || !output) {
        std::cerr << "failed to copy alarm image: " << source_image
                  << " -> " << output_path << '\n';
        return {};
    }
    output << input.rdbuf();
    last_save_time_ = std::chrono::steady_clock::now();
    has_last_save_time_ = true;
    last_saved_image_path_ = output_path;
    std::cout << "saved alarm image: " << output_path << '\n';
    return output_path;
}

/**
 * 保存 RGB 帧为 JPEG（带检测框和时间戳水印）。
 * 用于摄像头模式的实时告警保存。
 *
 * 流程：拷贝 RGB → 画检测框（红色）→ 画时间戳（右上角）→ JPEG 编码
 */
void AlarmManager::save_event_image(const std::string& source_image,
                                    const std::vector<Detection>& detections,
                                    const uint8_t* rgb_data,
                                    int width,
                                    int height,
                                    int frame_index,
                                    uint32_t sequence)
{
    if (!should_save_event()) {
        last_saved_image_path_.clear();
        return;
    }
    if (!rgb_data || width <= 0 || height <= 0) {
        last_saved_image_path_.clear();
        std::cerr << "skip alarm image save: invalid RGB frame from " << source_image << '\n';
        return;
    }
    if (!ensure_directory(config_.save_dir)) {
        last_saved_image_path_.clear();
        return;
    }

    // 拷贝 RGB 数据，在其上绘制检测框和时间戳
    std::vector<uint8_t> marked(rgb_data, rgb_data + static_cast<size_t>(width) * height * 3);
    for (const auto& det : detections) {
        draw_rgb_rect(marked, width, height, det.x, det.y, det.width, det.height);
        const int label_y = det.y >= 14 ? det.y - 12 : det.y + 3;
        draw_rgb_text(marked, width, height, std::max(0, det.x), label_y, det.label, 2);
    }
    draw_event_timestamp(marked, width, height);

    const std::string output_path = build_event_path(config_.save_dir, frame_index, sequence);
    if (write_rgb_jpeg(output_path, marked, width, height, 85)) {
        last_save_time_ = std::chrono::steady_clock::now();
        has_last_save_time_ = true;
        last_saved_image_path_ = output_path;
        std::cout << "saved alarm image: " << output_path
                  << " detections=" << detections.size() << '\n';
    } else {
        last_saved_image_path_.clear();
    }
}

/**
 * 冷却检查：距离上次保存是否超过 cooldown_seconds。
 * 避免同一事件的反复保存刷爆 eMMC。
 */
bool AlarmManager::should_save_event()
{
    if (config_.cooldown_seconds <= 0) {
        return true;
    }

    const auto now = std::chrono::steady_clock::now();
    if (has_last_save_time_) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            now - last_save_time_).count();
        if (elapsed < config_.cooldown_seconds) {
            return false;
        }
    }
    return true;
}

bool AlarmManager::should_save_sample()
{
    if (config_.sample_interval_seconds <= 0) {
        return true;
    }

    const auto now = std::chrono::steady_clock::now();
    if (has_last_sample_time_) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            now - last_sample_time_).count();
        if (elapsed < config_.sample_interval_seconds) {
            return false;
        }
    }
    return true;
}

// ============================================================
// GPIO / MQTT / 音频
// ============================================================

/** GPIO 告警输出：按 active_high 配置输出一个短脉冲 */
void AlarmManager::trigger_gpio()
{
    constexpr int kGpioPulseMs = 200;
    static std::atomic_bool pulse_running{false};

    const std::string gpio_chip = config_.gpio_chip;
    const int gpio_line = config_.gpio_line;
    const bool active_high = config_.active_high;

    if (gpio_chip.empty() || gpio_line < 0) {
        std::cerr << "GPIO alarm skipped: invalid config chip=" << gpio_chip
                  << " line=" << gpio_line << '\n';
        return;
    }

    bool expected = false;
    if (!pulse_running.compare_exchange_strong(expected, true)) {
        return;
    }

    try {
        std::thread([gpio_chip, gpio_line, active_high]() {
            struct PulseGuard {
                std::atomic_bool& running;
                ~PulseGuard() { running.store(false); }
            } guard{pulse_running};

            const int chip_fd = ::open(gpio_chip.c_str(), O_RDONLY | O_CLOEXEC);
            if (chip_fd < 0) {
                std::cerr << "GPIO alarm open failed: " << gpio_chip
                          << " error=" << std::strerror(errno) << '\n';
                return;
            }

            const uint8_t active_value = active_high ? 1 : 0;
            const uint8_t inactive_value = active_high ? 0 : 1;

            gpiohandle_request request{};
            request.lineoffsets[0] = static_cast<uint32_t>(gpio_line);
            request.flags = GPIOHANDLE_REQUEST_OUTPUT;
            request.lines = 1;
            request.default_values[0] = active_value;
            std::snprintf(request.consumer_label, sizeof(request.consumer_label), "luckfox-alarm");

            if (::ioctl(chip_fd, GPIO_GET_LINEHANDLE_IOCTL, &request) < 0) {
                std::cerr << "GPIO alarm request failed: " << gpio_chip
                          << " line=" << gpio_line
                          << " active_high=" << (active_high ? "true" : "false")
                          << " error=" << std::strerror(errno) << '\n';
                ::close(chip_fd);
                return;
            }

            ::usleep(kGpioPulseMs * 1000);

            gpiohandle_data data{};
            data.values[0] = inactive_value;
            if (::ioctl(request.fd, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &data) < 0) {
                std::cerr << "GPIO alarm reset failed: " << gpio_chip
                          << " line=" << gpio_line
                          << " error=" << std::strerror(errno) << '\n';
            }

            ::close(request.fd);
            ::close(chip_fd);

            std::cout << "GPIO alarm pulse: " << gpio_chip
                      << " line=" << gpio_line
                      << " active_high=" << (active_high ? "true" : "false")
                      << " pulse_ms=" << kGpioPulseMs << '\n';
        }).detach();
    } catch (const std::system_error& error) {
        pulse_running.store(false);
        std::cerr << "GPIO alarm thread failed: " << error.what() << '\n';
        return;
    }

    std::cout << "GPIO alarm pulse scheduled: " << gpio_chip
              << " line=" << gpio_line
              << " active_high=" << (active_high ? "true" : "false")
              << " pulse_ms=" << kGpioPulseMs << '\n';
}

/**
 * MQTT 发布 — 向 mosquitto broker 发送报警 JSON。
 *
 * 对每条 detection 发布独立 JSON，格式示例：
 * {
 *   "device_id": "luckfox-001",
 *   "event_time": "2026-06-04T17:51:20+08:00",
 *   "label": "fire",
 *   "score": 0.85,
 *   "bbox": {"x": 0, "y": 0, "width": 313, "height": 323},
 *   "frame_index": 6985,
 *   "sequence": 6985,
 *   "image_path": "",
 *   "serial_status": "ok"
 * }
 */
void AlarmManager::publish_mqtt(const std::vector<Detection>& detections,
                                int frame_index,
                                uint32_t sequence,
                                const std::string& image_path)
{
    if (detections.empty()) {
        return;
    }

    int published = 0;
    for (const auto& det : detections) {
        // 构建 JSON payload
        std::ostringstream payload;
        payload << std::fixed << std::setprecision(6)
                << "{"
                << "\"device_id\":\"" << json_escape(config_.device_id) << "\","
                << "\"event_time\":\"" << json_escape(event_time_iso8601()) << "\","
                << "\"label\":\"" << json_escape(det.label) << "\","
                << "\"score\":" << det.score << ","
                << "\"bbox\":{"
                << "\"x\":" << det.x << ","
                << "\"y\":" << det.y << ","
                << "\"width\":" << det.width << ","
                << "\"height\":" << det.height
                << "},"
                << "\"frame_index\":" << frame_index << ","
                << "\"sequence\":" << sequence << ","
                << "\"image_path\":\"" << json_escape(image_path) << "\","
                << "\"serial_status\":\"ok\""
                << "}";

        if (mqtt_publish_qos0(config_, payload.str())) {
            ++published;
        }
    }

    std::cout << "MQTT alarm publish: " << config_.mqtt_host << ':' << config_.mqtt_port
              << " topic " << config_.mqtt_topic
              << " published=" << published
              << " detections=" << detections.size() << '\n';
}

/** 音频播放（当前为占位，需接入扬声器后实现） */
void AlarmManager::play_audio()
{
    std::cout << "audio alarm placeholder: " << config_.audio_file << '\n';
}
