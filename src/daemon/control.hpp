// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hids {

// Serves one-line commands on the control endpoint: a Unix socket only its
// owner can open, or a named pipe on Windows. One command per connection;
// the answer ends with a NUL byte. Each connection is served on a thread of its
// own, so a slow command (a rescan) never holds up a status request.
class ControlServer {
  public:
    using Handler = std::function<std::string(const std::string&)>;

    ControlServer() = default;
    ~ControlServer() { stop(); }
    ControlServer(const ControlServer&) = delete;
    ControlServer& operator=(const ControlServer&) = delete;

    // Empty on success. Fails when another daemon already serves the endpoint.
    [[nodiscard]] std::string start(Handler handler);
    void stop();

  private:
    void serve();
    // Answers one connection; `connection` is a pipe HANDLE or a socket.
    void answer(std::intptr_t connection);
    // Runs answer() on a thread of its own, joining the threads that have ended.
    void spawn(std::intptr_t connection);
    void join_clients();

    struct Client {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    Handler handler_;
    std::thread thread_;
    std::mutex clients_mutex_;
    std::vector<Client> clients_;
    std::atomic<bool> stopping_{};
#ifdef _WIN32
    void* stop_event_{};
#else
    int listener_{-1};
    int wake_[2]{-1, -1};
#endif
};

// Sends one command to the running daemon. False when none is running.
[[nodiscard]] bool control_request(const std::string& line, std::string& answer);

} // namespace hids
