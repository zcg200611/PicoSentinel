#pragma once

#include "config.hpp"

class SecurityTerminalApp {
public:
    explicit SecurityTerminalApp(AppConfig config);

    int run();

private:
    int run_image_mode();
    int run_camera_mode();

    AppConfig config_;
};
