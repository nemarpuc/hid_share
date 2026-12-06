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
#include <cfloat>
#include <chrono>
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

// Sends a command; its answer arrives through update().
void send(App& app, const std::string& line) {
    app.talker->send(line);
    ++app.pending;
}

std::vector<std::string> read_log(const std::filesystem::path& folder) {
    std::ifstream file(folder / "daemon.log");
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(file, line))
        lines.push_back(line);
    const size_t keep = 200;
    if (lines.size() > keep)
        lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(keep));
    return lines;
}

// The next item goes at the right edge of the window, `width` wide.
void at_right(const float width) { ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - width); }

// A toggle on a line of framed widgets, centred on it.
bool framed_toggle(const char* id, bool* on) {
    const float shift = (ImGui::GetFrameHeight() - look::px(20.0F)) / 2.0F;
    if (shift > 0.0F)
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + shift);
    return look::toggle(id, on);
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

// One device: a row of the table, and a line of details under it.
void draw_device(App& app, const std::string& serial) {
    ImGui::PushID(serial.c_str());
    const std::string state = device_value(app, serial, "state");
    const bool active = state == "active";
    const bool connected = active || state == "connected";
    const bool enabled = device_value(app, serial, "enabled") != "no";
    const bool learning = value(app, "learning") == serial;

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    const std::string title = std::string(active      ? "[>] "
                                          : connected ? "[x] "
                                          : enabled   ? "[ ] "
                                                      : "[-] ") +
                              device_value(app, serial, "name") + "  (" +
                              device_value(app, serial, "link") + ")";
    ImGui::TextUnformatted(title.c_str());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s\n[>] has the input  [x] connected  [ ] not connected  [-] off",
                          serial.c_str());

    ImGui::TableSetColumnIndex(1);
    ImGui::BeginDisabled(!connected);
    if (ImGui::Button(active ? "Back to PC" : "Switch", ImVec2(-FLT_MIN, 0.0F)))
        send(app, active ? "pc" : "switch " + serial);
    ImGui::EndDisabled();

    ImGui::TableSetColumnIndex(2);
    bool on = enabled;
    if (framed_toggle("enabled", &on))
        send(app, "enable " + serial + (on ? " on" : " off"));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(on ? "On: connected whenever it is plugged in" : "Off: left alone");

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::Indent(look::px(28.0F));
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
    ImGui::PushTextWrapPos(0.0F);
    if (!status.empty())
        look::dim(status.c_str());
    if (!adb.empty())
        look::dim(("ADB: " + adb).c_str());
    ImGui::PopTextWrapPos();
    ImGui::Unindent(look::px(28.0F));
    ImGui::PopID();
}

// A setting: its label at the left, a toggle at the right edge.
bool setting(const char* label, const char* tip, bool* on) {
    look::row(label, tip, look::px(40.0F));
    ImGui::PushID(label);
    const bool clicked = framed_toggle("toggle", on);
    ImGui::PopID();
    look::row_end();
    return clicked;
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
    // Windows' prompt may wait for the user; the window says "starting" meanwhile.
    app.starting_until = now + 30.0;
    app.talker->refresh();
}

Talker::Talker(std::function<void()> wake) : wake_(std::move(wake)) {
    thread_ = std::thread([this] { loop(); });
}

Talker::~Talker() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    signal_.notify_all();
    thread_.join();
}

void Talker::send(const std::string& line) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(line);
    }
    signal_.notify_all();
}

void Talker::refresh() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        refresh_ = true;
    }
    signal_.notify_all();
}

Talker::News Talker::take() {
    const std::lock_guard<std::mutex> lock(mutex_);
    News out = std::move(news_);
    news_ = News{};
    news_.running = out.running;
    out.pending = queue_.size() + (sending_ ? 1 : 0);
    return out;
}

void Talker::loop() {
    auto last_log = std::chrono::steady_clock::time_point{};
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        signal_.wait_for(lock, std::chrono::duration<double>(poll_seconds),
                         [this] { return stop_ || refresh_ || !queue_.empty(); });
        if (stop_)
            return;
        refresh_ = false;
        std::string command;
        if (!queue_.empty()) {
            command = std::move(queue_.front());
            queue_.pop_front();
            sending_ = true;
        }
        lock.unlock();
        std::string answer;
        bool answered = true;
        if (!command.empty())
            answered = hids::control_request(command, answer);
        // The status after every command, so its effect is seen at once.
        std::string status;
        const bool running = hids::control_request("status", status);
        std::vector<std::string> log;
        bool log_read = false;
        const auto clock = std::chrono::steady_clock::now();
        if (clock - last_log >= std::chrono::seconds(1) || !command.empty()) {
            std::string folder;
            std::istringstream lines(status);
            std::string line;
            while (std::getline(lines, line)) {
                if (line.rfind("settings=", 0) == 0)
                    folder = line.substr(9);
            }
            log = read_log(folder.empty() ? hids::settings_dir() : folder);
            log_read = true;
            last_log = clock;
        }
        lock.lock();
        sending_ = false;
        if (!command.empty()) {
            news_.answers.emplace_back(command, answered ? answer : std::string());
            news_.answered_any = true;
        }
        news_.fresh = true;
        news_.running = running;
        news_.status = std::move(status);
        if (log_read)
            news_.log = std::move(log);
        lock.unlock();
        wake_();
        lock.lock();
    }
}

void update(App& app, const double) {
    Talker::News news = app.talker->take();
    app.pending = news.pending;
    for (auto& [command, answer] : news.answers) {
        while (!answer.empty() && answer.back() == '\n')
            answer.pop_back();
        if (answer.empty() && command != "quit") {
            app.failed = true;
            app.message = "The daemon did not answer \"" + command + "\".";
            continue;
        }
        app.failed = answer.rfind("error=", 0) == 0;
        app.message = app.failed ? answer.substr(6) : std::string();
    }
    if (!news.log.empty())
        app.log = std::move(news.log);
    if (!news.fresh)
        return;
    app.known = true;
    app.running = news.running;
    app.status.clear();
    app.devices.clear();
    app.fresh.clear();
    if (!app.running)
        return;
    app.starting_until = 0.0;
    std::istringstream lines(news.status);
    std::string line;
    while (std::getline(lines, line)) {
        const size_t equals = line.find('=');
        if (equals == std::string::npos)
            continue;
        const std::string key = line.substr(0, equals);
        app.status[key] = line.substr(equals + 1);
        if (key == "autostart")
            app.autostart = app.status[key] == "yes";
        else if (key == "auto_connect")
            app.auto_connect = app.status[key] == "yes";
        if (key.rfind("device.", 0) == 0 && key.size() > 12 &&
            key.compare(key.size() - 5, 5, ".name") == 0)
            app.devices.push_back(key.substr(7, key.size() - 12));
        else if (key.rfind("new.", 0) == 0)
            app.fresh.push_back(key.substr(4));
    }
}

void draw(App& app, const double now) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("hid_share", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    if (!app.known) {
        ImGui::TextUnformatted("Asking the daemon...");
    } else if (!app.running) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(now < app.starting_until ? "Starting the daemon..."
                                                        : "The daemon is not running.");
        if (now >= app.starting_until) {
            ImGui::SameLine();
            if (ImGui::Button("Start the daemon"))
                start_daemon(app, now);
        }
    } else {
        const bool remote = value(app, "state") == "device";
        std::string input = remote ? "Input: a device" : "Input: this computer";
        for (const std::string& serial : app.devices) {
            if (device_value(app, serial, "state") == "active")
                input = "Input: " + device_value(app, serial, "name");
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(input.c_str());
        const float stop_width = look::px(110.0F);
        at_right(stop_width);
        if (ImGui::Button("Stop daemon", ImVec2(stop_width, 0.0F)))
            send(app, "quit");

        // What keeps it from working, with what to do about it.
        ImGui::PushTextWrapPos(0.0F);
        for (const char* key : {"capture_error", "usb_error", "config_error", "scan_error"}) {
            const std::string text = value(app, key);
            if (!text.empty())
                ImGui::Text("[!] %s", text.c_str());
        }
        const std::string ignored = value(app, "config_ignored");
        if (!ignored.empty())
            look::dim(("Not used by this version (safe to delete): " + ignored).c_str());
        ImGui::PopTextWrapPos();

        look::heading("Devices");
        if (ImGui::Button("Look for devices"))
            send(app, "rescan");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Searches for phones and for boards on every serial port");
        if (app.pending != 0) {
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            look::dim("working...");
        }
        if (app.devices.empty() && app.fresh.empty())
            look::dim("Plug in a phone or a board, then press Look for devices.");
        if (!app.devices.empty() &&
            ImGui::BeginTable("devices", 3,
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX)) {
            ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("switch", ImGuiTableColumnFlags_WidthFixed, look::px(110.0F));
            ImGui::TableSetupColumn("enabled", ImGuiTableColumnFlags_WidthFixed, look::px(44.0F));
            for (const std::string& serial : app.devices)
                draw_device(app, serial);
            ImGui::EndTable();
        }
        for (const std::string& serial : app.fresh) {
            ImGui::PushID(serial.c_str());
            if (ImGui::Button("Add", ImVec2(look::px(60.0F), 0.0F)))
                send(app, "add " + serial);
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s  (%s, %s)", value(app, "new." + serial).c_str(), serial.c_str(),
                        value(app, "new_link." + serial).c_str());
            ImGui::PopID();
        }
    }

    look::heading("Settings");
    ImGui::BeginDisabled(!app.running);
    bool autostart = app.autostart;
    if (setting("Start the daemon at login", "It then stays in the tray (notification area)",
                &autostart)) {
        send(app, std::string("autostart ") + (autostart ? "on" : "off"));
        app.autostart = autostart;
    }
    bool auto_connect = app.auto_connect;
    if (setting("Connect known devices automatically",
                "On: a device with a file is connected as soon as it is found, also right "
                "after login. Off: only when Look for devices is pressed.",
                &auto_connect)) {
        send(app, std::string("autoconnect ") + (auto_connect ? "on" : "off"));
        app.auto_connect = auto_connect;
    }
    ImGui::EndDisabled();
    if (ImGui::Button("Open the settings folder"))
        open_folder(value(app, "settings").empty() ? hids::settings_dir() : value(app, "settings"));
    ImGui::SameLine();
    ImGui::BeginDisabled(!app.running);
    if (ImGui::Button("Reload the files"))
        send(app, "reload");
    ImGui::EndDisabled();
    look::dim(
        "Device files: device/<serial>.ini (USB ids, names, port).  hid_share " HID_SHARE_VERSION);

    if (!app.message.empty()) {
        ImGui::PushTextWrapPos(0.0F);
        ImGui::Text("%s%s", app.failed ? "[!] " : "", app.message.c_str());
        ImGui::PopTextWrapPos();
    }

    look::heading("Log");
    ImGui::BeginChild("log", ImVec2(0.0F, 0.0F), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_HorizontalScrollbar);
    for (const std::string& line : app.log)
        ImGui::TextUnformatted(line.c_str());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0F)
        ImGui::SetScrollHereY(1.0F);
    ImGui::EndChild();
    ImGui::End();
}

} // namespace gui
