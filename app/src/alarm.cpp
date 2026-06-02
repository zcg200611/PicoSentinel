#include "alarm.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sstream>
#include <utility>

#include <sys/stat.h>
#include <sys/types.h>

#include <jpeglib.h>

namespace {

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

std::string event_timestamp()
{
    std::time_t now = std::time(nullptr);
    std::tm local_time{};
    localtime_r(&now, &local_time);

    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y%m%d_%H%M%S", &local_time);
    return text;
}

std::string event_time_label()
{
    std::time_t now = std::time(nullptr);
    std::tm local_time{};
    localtime_r(&now, &local_time);

    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y.%m.%d %H:%M:%S", &local_time);
    return text;
}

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
    case '.': { static const char* g[] = {"000", "000", "000", "000", "010"}; return g[row]; }
    case ':': { static const char* g[] = {"000", "010", "000", "010", "000"}; return g[row]; }
    default:  { static const char* g[] = {"000", "000", "000", "000", "000"}; return g[row]; }
    }
}

int text_pixel_width(const std::string& text, int scale)
{
    const int glyph_w = 3 * scale;
    const int advance = glyph_w + scale;
    return static_cast<int>(text.size()) * advance + scale;
}

void draw_rgb_text(std::vector<uint8_t>& rgb, int width, int height,
                   int x, int y, const std::string& text, int scale)
{
    if (rgb.empty() || width <= 0 || height <= 0 || scale <= 0) {
        return;
    }

    const int glyph_h = 5 * scale;
    const int bg_w = text_pixel_width(text, scale);
    const int bg_h = glyph_h + 2 * scale;
    fill_rgb_rect(rgb, width, height, x - scale, y - scale, bg_w, bg_h, 245, 245, 245);

    const int advance = 4 * scale;
    int cursor_x = x;
    for (char ch : text) {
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

void draw_event_timestamp(std::vector<uint8_t>& rgb, int width, int height)
{
    const std::string label = event_time_label();
    const int scale = 2;
    const int margin = 8;
    const int x = std::max(margin, width - margin - text_pixel_width(label, scale) + scale);
    draw_rgb_text(rgb, width, height, x, margin, label, scale);
}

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

    constexpr int kThickness = 3;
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

    if (config_.enable_save_image) {
        save_event_image(source_image, detections, rgb_data, width, height, frame_index, sequence);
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
    if (!should_save_event()) {
        return;
    }
    if (!ensure_directory(config_.save_dir)) {
        return;
    }

    const std::string output_path = build_event_path(config_.save_dir, 0, 0);
    std::ifstream input(source_image, std::ios::binary);
    std::ofstream output(output_path, std::ios::binary);
    if (!input || !output) {
        std::cerr << "failed to copy alarm image: " << source_image
                  << " -> " << output_path << '\n';
        return;
    }
    output << input.rdbuf();
    last_save_time_ = std::chrono::steady_clock::now();
    has_last_save_time_ = true;
    std::cout << "saved alarm image: " << output_path << '\n';
}

void AlarmManager::save_event_image(const std::string& source_image,
                                    const std::vector<Detection>& detections,
                                    const uint8_t* rgb_data,
                                    int width,
                                    int height,
                                    int frame_index,
                                    uint32_t sequence)
{
    if (!should_save_event()) {
        return;
    }
    if (!rgb_data || width <= 0 || height <= 0) {
        std::cerr << "skip alarm image save: invalid RGB frame from " << source_image << '\n';
        return;
    }
    if (!ensure_directory(config_.save_dir)) {
        return;
    }

    std::vector<uint8_t> marked(rgb_data, rgb_data + static_cast<size_t>(width) * height * 3);
    for (const auto& det : detections) {
        draw_rgb_rect(marked, width, height, det.x, det.y, det.width, det.height);
    }
    draw_event_timestamp(marked, width, height);

    const std::string output_path = build_event_path(config_.save_dir, frame_index, sequence);
    if (write_rgb_jpeg(output_path, marked, width, height, 85)) {
        last_save_time_ = std::chrono::steady_clock::now();
        has_last_save_time_ = true;
        std::cout << "saved alarm image: " << output_path
                  << " detections=" << detections.size() << '\n';
    }
}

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
