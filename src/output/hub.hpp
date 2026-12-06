// SPDX-License-Identifier: MIT
#pragma once

#include "port.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hids {

// Where the input for one target goes. Calls only queue: the link's own thread
// sums the motion and delivers keys and buttons in order.
class Sink {
  public:
    virtual ~Sink() = default;
    virtual void move(int32_t dx, int32_t dy) = 0;
    virtual void scroll(int32_t wheel, int32_t pan) = 0;
    // One-based button number.
    virtual void button(unsigned button, bool down) = 0;
    // Keyboard page usage, modifiers included (0xE0-0xE7).
    virtual void key(uint16_t usage, bool down) = 0;
    // Consumer page usage.
    virtual void media(uint16_t usage, bool down) = 0;
};

// Owns the open targets ("links"), whichever way each is reached. Each link has
// a Port of its own, a lock for the calls on it and a thread that sends to it,
// so a target that is slow or being opened never holds up another. A report goes
// out as soon as the one before it has completed; motion that comes meanwhile is
// summed into the next.
class Hub {
  public:
    static constexpr int max_links = 8;

    Hub();
    ~Hub();
    Hub(const Hub&) = delete;
    Hub& operator=(const Hub&) = delete;

    // Empty when at least one way of reaching a target started.
    [[nodiscard]] std::string start();
    void stop();

    // Lists the targets of every way of reaching one.
    [[nodiscard]] std::vector<TargetInfo> scan(const ScanRequest& request, std::string& error);
    // Opens the target at that index of the last scan(). Returns the link, or -1
    // with the reason in error.
    [[nodiscard]] int open(size_t index, const MimDevice& mim, std::string& error);
    void close(int link);
    // Asks the target whether its link is still there; marks it failed if not.
    void check(int link);
    // Open and not failed.
    [[nodiscard]] bool alive(int link) const noexcept;
    [[nodiscard]] std::string failure(int link) const;
    [[nodiscard]] Sink& sink(int link) noexcept;

    int start_proxy(int link, uint16_t port, bool& held, bool& absent);

  private:
    enum : uint8_t { event_button, event_key, event_media };

    struct Event {
        uint8_t kind;
        uint16_t code;
        bool down;
    };
    class LinkSink final : public Sink {
      public:
        void bind(Hub* hub, int link) noexcept {
            hub_ = hub;
            link_ = static_cast<size_t>(link);
        }
        void move(int32_t dx, int32_t dy) override;
        void scroll(int32_t wheel, int32_t pan) override;
        void button(unsigned button, bool down) override;
        void key(uint16_t usage, bool down) override;
        void media(uint16_t usage, bool down) override;

      private:
        Hub* hub_{};
        size_t link_{};
    };
    struct Link {
        std::unique_ptr<Port> port;
        std::mutex port_lock;
        std::string last_serial;
        // Claimed by an open target; guarded by Hub::slots_.
        bool taken{};
        std::atomic<bool> open{};
        std::atomic<bool> failed{};
        mutable std::mutex note;
        std::string failure;

        // The queue, guarded by `queue`.
        std::mutex queue;
        std::condition_variable wake;
        int64_t dx{};
        int64_t dy{};
        int64_t wheel{};
        int64_t pan{};
        std::array<Event, 128> events{};
        size_t head{};
        size_t count{};
        bool stopping{};
        std::thread sender;
        LinkSink sink;
    };

    void push(Link& link, const Event& event);
    void run(Link& link);
    void deliver(Link& link, const int64_t (&motion)[4], const Event* events, size_t count);
    void fail(Link& link, const std::string& why);
    void close_locked(Link& link);

    std::vector<std::unique_ptr<Backend>> backends_;
    std::vector<std::string> start_errors_;
    std::vector<size_t> found_counts_;
    std::vector<TargetInfo> found_;
    std::mutex scan_lock_;

    std::mutex slots_;
    std::array<Link, max_links> links_{};
};

} // namespace hids
