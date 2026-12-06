// SPDX-License-Identifier: MIT
#pragma once

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gui {

// How often the daemon's status is read while the window is shown.
inline constexpr double poll_seconds = 0.25;

// Talks to the daemon on a thread of its own, so the window never waits for an
// answer: commands are sent in order, and the status is read between them.
class Talker {
  public:
    // `wake` is called (from the talker's thread) whenever there is news.
    explicit Talker(std::function<void()> wake);
    ~Talker();
    Talker(const Talker&) = delete;
    Talker& operator=(const Talker&) = delete;

    void send(const std::string& line);
    // Asks for the status now instead of at the next poll.
    void refresh();

    struct News {
        bool fresh{};
        bool running{};
        std::string status;
        std::vector<std::string> log;
        // Answers to the commands sent, in order: the command and its answer
        // ("" when the daemon did not answer).
        std::vector<std::pair<std::string, std::string>> answers;
        bool answered_any{};
        // Commands still waiting for their answer.
        size_t pending{};
    };
    // What came since the last call.
    [[nodiscard]] News take();

  private:
    void loop();

    std::function<void()> wake_;
    std::mutex mutex_;
    std::condition_variable signal_;
    std::deque<std::string> queue_;
    bool refresh_{};
    bool stop_{};
    bool sending_{};
    News news_;
    std::thread thread_;
};

struct App {
    std::filesystem::path program_dir;
    bool running{};
    // Whether any status has been read yet.
    bool known{};
    // The daemon was started from here and has not answered yet.
    double starting_until{};
    std::map<std::string, std::string> status;
    // The serials of the devices with a file, in the daemon's order.
    std::vector<std::string> devices;
    std::vector<std::string> fresh;
    bool autostart{};
    bool auto_connect{true};
    std::string message;
    bool failed{};
    size_t pending{};
    std::vector<std::string> log;
    Talker* talker{};
};

// Takes in what the talker has learned.
void update(App& app, double now);
void draw(App& app, double now);
void start_daemon(App& app, double now);
[[nodiscard]] std::filesystem::path program_directory();

} // namespace gui
