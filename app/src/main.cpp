#include "config.hpp"
#include "runtime.hpp"

#include <exception>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool file_exists(const std::string& path)
{
    std::ifstream file(path);
    return file.good();
}

std::string default_config_path()
{
    const std::vector<std::string> candidates = {
        "config/app/security-terminal.ini",
        "../config/app/security-terminal.ini",
        "../../config/app/security-terminal.ini",
        "/opt/luckfox-ai-security/config/security-terminal.ini",
    };

    for (const auto& path : candidates) {
        if (file_exists(path)) {
            return path;
        }
    }

    return candidates.front();
}

} // namespace

int main(int argc, char* argv[])
{
    const std::string config_path = argc > 1 ? argv[1] : default_config_path();

    try {
        const AppConfig config = load_config(config_path);

        std::cout << "Luckfox AI Security Terminal" << '\n';
        std::cout << "config: " << config_path << '\n';

        SecurityTerminalApp app(config);
        return app.run();
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
