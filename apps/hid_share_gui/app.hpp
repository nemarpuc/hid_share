// SPDX-License-Identifier: MIT
#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace gui {

// How often the daemon's status is read while the window is shown.
inline constexpr double poll_seconds = 0.25;

struct App {
    std::filesystem::path program_dir;
    bool running{};
    // The daemon was started from here and has not answered yet.
    double starting_until{};
    std::map<std::string, std::string> status;
    // The serials of the devices with a file, in the daemon's order.
    std::vector<std::string> devices;
    std::vector<std::string> fresh;
    bool autostart{};
    std::string message;
    bool failed{};
    std::vector<std::string> log;
    double next_poll{};
    double next_log{};
};

void poll(App& app, double now);
void draw(App& app, double now);
void start_daemon(App& app, double now);
[[nodiscard]] std::filesystem::path program_directory();

} // namespace gui
