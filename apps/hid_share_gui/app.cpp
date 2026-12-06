// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "look.hpp"

#include "control.hpp"
#include "paths.hpp"
#include "process.hpp"

#include <imgui.h>

#if defined(_WIN32)
#include <windows.h>
// After windows.h, which it needs.
#include <shellapi.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <fstream>
#include <sstream>

namespace gui {
namespace {

std::filesystem::path daemon_program(const App& app) {
#ifdef _WIN32
    return app.program_dir / "hid_share_daemon.exe";
#else
    return app.program_dir / "hid_share_daemon";
#endif
}

std::string value(const App& app, const std::string& key) {
    const auto found = app.status.find(key);
    return found != app.status.end() ? found->second : std::string();
}

std::string device_value(const App& app, const std::string& serial, const char* key) {
    return value(app, "device." + serial + "." + key);
}

// Sends a command; shows its error, if any, at the bottom.
void send(App& app, const std::string& line) {
    std::string answer;
    if (!hids::control_request(line, answer)) {
        app.message = "The daemon is not running.";
        app.failed = true;
        return;
    }
    while (!answer.empty() && answer.back() == '\n')
        answer.pop_back();
    app.failed = answer.rfind("error=", 0) == 0;
    app.message = app.failed ? answer.substr(6) : std::string();
    app.next_poll = 0.0;
}

void read_log(App& app) {
    const std::string folder = value(app, "settings");
    std::ifstream file(std::filesystem::path(folder.empty() ? hids::settings_dir() : folder) /
                       "daemon.log");
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(file, line))
        lines.push_back(line);
    const size_t keep = 200;
    if (lines.size() > keep)
        lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(keep));
    app.log = std::move(lines);
}

void open_folder(const std::string& path) {
#if defined(_WIN32)
    static_cast<void>(hids::spawn_detached({"explorer.exe", path}));
#elif defined(__APPLE__)
    static_cast<void>(hids::spawn_detached({"open", path}));
#else
    static_cast<void>(hids::spawn_detached({"xdg-open", path}));
#endif
}

void draw_device(App& app, const std::string& serial) {
    ImGui::PushID(serial.c_str());
    const std::string state = device_value(app, serial, "state");
    const bool active = state == "active";
    const bool connected = active || state == "connected";
    const bool enabled = device_value(app, serial, "enabled") != "no";
    const bool learning = value(app, "learning") == serial;

    ImGui::TextUnformatted(active ? "[>]" : connected ? "[x]" : enabled ? "[ ]" : "[-]");
    ImGui::SameLine();
    const std::string title =
        device_value(app, serial, "name") + "  (" + device_value(app, serial, "link") + ")";
    ImGui::TextUnformatted(title.c_str());

    ImGui::SameLine(ImGui::GetContentRegionAvail().x - look::px(150.0F) +
                    ImGui::GetCursorStartPos().x);
    ImGui::BeginDisabled(!connected);
    if (ImGui::Button(active ? "Back to PC" : "Switch", ImVec2(look::px(100.0F), 0.0F)))
        send(app, active ? "pc" : "switch " + serial);
    ImGui::EndDisabled();
    ImGui::SameLine();
    bool on = enabled;
    if (look::toggle("enabled", &on))
        send(app, "enable " + serial + (on ? " on" : " off"));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(on ? "On: opened whenever it is plugged in" : "Off: left alone");

    ImGui::Indent(look::px(30.0F));
    const std::string key = device_value(app, serial, "switch_key");
    ImGui::AlignTextToFramePadding();
    if (learning)
        ImGui::TextUnformatted("Press the shortcut now (Esc cancels)...");
    else
        ImGui::Text("Shortcut: %s", key.empty() ? "none" : key.c_str());
    ImGui::SameLine();
    if (learning) {
        if (ImGui::SmallButton("Cancel"))
            send(app, "learn cancel");
    } else {
        if (ImGui::SmallButton("Set"))
            send(app, "learn " + serial);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Press a key combination or a side mouse button after this");
        if (!key.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear"))
                send(app, "key " + serial + " none");
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Forget"))
        ImGui::OpenPopup("forget");
    if (ImGui::BeginPopup("forget")) {
        ImGui::Text("Remove %s and its file?", serial.c_str());
        if (ImGui::Button("Remove")) {
            send(app, "forget " + serial);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Keep"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    const std::string status = device_value(app, serial, "status");
    const std::string adb = device_value(app, serial, "adb");
    if (!status.empty())
        look::dim(status.c_str());
    if (!adb.empty())
        look::dim(("ADB: " + adb).c_str());
    ImGui::Unindent(look::px(30.0F));
    ImGui::Separator();
    ImGui::PopID();
}

} // namespace

std::filesystem::path program_directory() {
    std::error_code ignored;
#if defined(_WIN32)
    char buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    return std::filesystem::path(buffer).parent_path();
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof buffer;
    if (_NSGetExecutablePath(buffer, &size) != 0)
        return {};
    return std::filesystem::canonical(buffer, ignored).parent_path();
#else
    return std::filesystem::read_symlink("/proc/self/exe", ignored).parent_path();
#endif
}

void start_daemon(App& app, const double now) {
    const std::filesystem::path program = daemon_program(app);
    if (app.program_dir.empty()) {
        app.message = "This program's folder is unknown.";
        app.failed = true;
        return;
    }
#ifdef _WIN32
    // The daemon asks for administrator rights (its manifest), so Windows shows
    // its prompt here. It runs on its own: closing this window leaves it running.
    const std::wstring path = program.wstring();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = path.c_str();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info)) {
        app.failed = true;
        app.message = GetLastError() == ERROR_CANCELLED
                          ? "Administrator rights were not given, so the daemon did not start. "
                            "Without them it cannot see games that run as administrator."
                          : "Could not start " + program.string();
        return;
    }
#else
    // Its own session: closing this window leaves it running.
    if (!hids::spawn_detached({program.string()})) {
        app.message = "Could not start " + program.string();
        app.failed = true;
        return;
    }
#endif
    app.starting_until = now + 5.0;
    app.next_poll = now + 0.3;
}

void poll(App& app, const double now) {
    std::string answer;
    app.running = hids::control_request("status", answer);
    app.status.clear();
    app.devices.clear();
    app.fresh.clear();
    if (!app.running)
        return;
    app.starting_until = 0.0;
    std::istringstream lines(answer);
    std::string line;
    while (std::getline(lines, line)) {
        const size_t equals = line.find('=');
        if (equals == std::string::npos)
            continue;
        const std::string key = line.substr(0, equals);
        app.status[key] = line.substr(equals + 1);
        if (key == "autostart")
            app.autostart = app.status[key] == "yes";
        if (key.rfind("device.", 0) == 0 && key.size() > 12 &&
            key.compare(key.size() - 5, 5, ".name") == 0)
            app.devices.push_back(key.substr(7, key.size() - 12));
        else if (key.rfind("new.", 0) == 0)
            app.fresh.push_back(key.substr(4));
    }
    if (now >= app.next_log) {
        read_log(app);
        app.next_log = now + 1.0;
    }
}

void draw(App& app, const double now) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("hid_share", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    if (!app.running) {
        ImGui::TextUnformatted(now < app.starting_until ? "Starting the daemon..."
                                                        : "The daemon is not running.");
        if (now >= app.starting_until && ImGui::Button("Start the daemon"))
            start_daemon(app, now);
    } else {
        const bool remote = value(app, "state") == "device";
        ImGui::Text("Input: %s", remote ? "a device" : "this computer");
        for (const std::string& serial : app.devices) {
            if (device_value(app, serial, "state") == "active") {
                ImGui::SameLine();
                ImGui::Text("(%s)", device_value(app, serial, "name").c_str());
            }
        }
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - look::px(110.0F) +
                        ImGui::GetCursorStartPos().x);
        if (ImGui::Button("Stop daemon", ImVec2(look::px(110.0F), 0.0F)))
            send(app, "quit");

        // What keeps it from working, with what to do about it.
        for (const char* key : {"capture_error", "usb_error", "config_error", "scan_error"}) {
            const std::string text = value(app, key);
            if (!text.empty()) {
                ImGui::PushTextWrapPos(0.0F);
                ImGui::Text("[!] %s", text.c_str());
                ImGui::PopTextWrapPos();
            }
        }
        const std::string ignored = value(app, "config_ignored");
        if (!ignored.empty()) {
            ImGui::PushTextWrapPos(0.0F);
            look::dim(("Not used by this version (safe to delete): " + ignored).c_str());
            ImGui::PopTextWrapPos();
        }

        look::heading("Devices");
        ImGui::SameLine();
        if (look::icon_button_refresh("rescan", "Look for phones and boards"))
            send(app, "rescan");
        if (app.devices.empty() && app.fresh.empty())
            look::dim("Plug in a phone or a board, then press the refresh button.");
        for (const std::string& serial : app.devices)
            draw_device(app, serial);
        for (const std::string& serial : app.fresh) {
            ImGui::PushID(serial.c_str());
            if (ImGui::Button("Add"))
                send(app, "add " + serial);
            ImGui::SameLine();
            ImGui::Text("%s  (%s, %s)", value(app, "new." + serial).c_str(), serial.c_str(),
                        value(app, "new_link." + serial).c_str());
            ImGui::PopID();
        }
    }

    look::heading("Settings");
    bool autostart = app.autostart;
    ImGui::BeginDisabled(!app.running);
    if (look::toggle("autostart", &autostart)) {
        send(app, std::string("autostart ") + (autostart ? "on" : "off"));
        app.autostart = autostart && !app.failed;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextUnformatted("Start the daemon at login");
    if (ImGui::Button("Open the settings folder"))
        open_folder(value(app, "settings").empty() ? hids::settings_dir() : value(app, "settings"));
    ImGui::SameLine();
    look::dim("Device files: device/<serial>.ini (USB ids, names, port). Reload after editing.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Reload"))
        send(app, "reload");

    if (!app.message.empty()) {
        ImGui::PushTextWrapPos(0.0F);
        ImGui::Text("%s%s", app.failed ? "[!] " : "", app.message.c_str());
        ImGui::PopTextWrapPos();
    }

    look::heading("Log");
    ImGui::BeginChild("log", ImVec2(0.0F, 0.0F), ImGuiChildFlags_Borders);
    for (const std::string& line : app.log)
        ImGui::TextUnformatted(line.c_str());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0F)
        ImGui::SetScrollHereY(1.0F);
    ImGui::EndChild();
    ImGui::End();
}

} // namespace gui
