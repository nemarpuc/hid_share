// SPDX-License-Identifier: MIT
//
// The Linux backend: reads the kernel's input devices directly and takes them
// with EVIOCGRAB. It sees every key whatever window has the focus (a full-screen
// game included) and works under X11, any Wayland compositor and the console.
// It needs read access to /dev/input/event*: membership of the `input` group.
#include "capture.hpp"
#include "task_queue.hpp"

#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <set>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <vector>

namespace hids {
namespace {

// How often devices plugged in later are looked for.
constexpr auto rescan_period = std::chrono::seconds(2);

bool has_bit(const unsigned long* bits, const unsigned index) noexcept {
    constexpr unsigned word = 8 * sizeof(unsigned long);
    return ((bits[index / word] >> (index % word)) & 1UL) != 0;
}

class EvdevCapture final : public Capture {
  public:
    ~EvdevCapture() override {
        for (const Device& device : devices_) {
            if (device.grabbed)
                ioctl(device.fd, EVIOCGRAB, 0);
            close(device.fd);
        }
    }

    const char* name() const noexcept override { return "evdev"; }

    std::string start(CaptureHandler& handler) override {
        handler_ = &handler;
        bool denied = false;
        scan(&denied);
        if (!devices_.empty())
            return {};
        if (denied)
            return "no permission to read /dev/input/event*. Run: sudo usermod -aG input $USER "
                   "and log out and back in";
        return "no keyboard or mouse was found under /dev/input";
    }

    bool grab() override {
        wanted_ = true;
        grab_when_idle();
        return true;
    }

    void release() override {
        wanted_ = false;
        for (Device& device : devices_) {
            if (device.grabbed)
                ioctl(device.fd, EVIOCGRAB, 0);
            device.grabbed = false;
        }
        grabbed_ = false;
    }

    void run() override {
        std::vector<pollfd> fds;
        auto next_scan = std::chrono::steady_clock::now() + rescan_period;
        while (!stopping_.load(std::memory_order_acquire)) {
            fds.clear();
            fds.push_back({tasks_.fd(), POLLIN, 0});
            for (const Device& device : devices_)
                fds.push_back({device.fd, POLLIN, 0});
            const int ready = poll(fds.data(), fds.size(), 1000);
            if (std::chrono::steady_clock::now() >= next_scan) {
                scan(nullptr);
                next_scan = std::chrono::steady_clock::now() + rescan_period;
            }
            if (ready <= 0)
                continue;
            if ((fds[0].revents & POLLIN) != 0)
                tasks_.drain();
            std::vector<int> gone;
            // Handlers do not change the list, so the indexes still match.
            const size_t count = std::min(fds.size() - 1, devices_.size());
            for (size_t index = 0; index < count; ++index) {
                const short events = fds[index + 1].revents;
                if ((events & POLLIN) != 0)
                    read_device(devices_[index]);
                if ((events & (POLLERR | POLLHUP | POLLNVAL)) != 0)
                    gone.push_back(devices_[index].fd);
            }
            if (!gone.empty())
                drop(gone);
        }
    }

    void stop() override {
        stopping_.store(true, std::memory_order_release);
        tasks_.post([] {});
    }

    void post(std::function<void()> task) override { tasks_.post(std::move(task)); }

  private:
    struct Device {
        int fd{-1};
        std::string path;
        bool grabbed{};
        double dx{};
        double dy{};
        double wheel{};
        double pan{};
        // The keys and buttons this device holds down: they go away with it.
        std::bitset<KEY_CNT> keys{};
    };

    [[nodiscard]] bool any_key_held() const {
        return std::any_of(devices_.begin(), devices_.end(),
                           [](const Device& device) { return device.keys.any(); });
    }

    void scan(bool* denied) {
        std::error_code ignored;
        // Opening an event node takes milliseconds, and this runs on the thread that
        // forwards the mouse: a node found to be neither a mouse nor a keyboard is
        // not opened again until it goes away.
        std::set<std::string> present;
        for (const auto& entry : std::filesystem::directory_iterator("/dev/input", ignored)) {
            const std::string path = entry.path().string();
            if (entry.path().filename().string().rfind("event", 0) != 0)
                continue;
            present.insert(path);
            if (rejected_.count(path) != 0 ||
                std::any_of(devices_.begin(), devices_.end(),
                            [&](const Device& device) { return device.path == path; }))
                continue;
            const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) {
                if (denied != nullptr && (errno == EACCES || errno == EPERM))
                    *denied = true;
                continue;
            }
            unsigned long keys[KEY_MAX / (8 * sizeof(unsigned long)) + 1]{};
            unsigned long rel[REL_MAX / (8 * sizeof(unsigned long)) + 1]{};
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
            ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
            const bool mouse = has_bit(rel, REL_X) && has_bit(keys, BTN_LEFT);
            // Any key at all: a keypad or a macro pad can hold a shortcut too.
            bool keyboard = false;
            for (unsigned code = KEY_ESC; code < BTN_MISC && !keyboard; ++code)
                keyboard = has_bit(keys, code);
            if (!mouse && !keyboard) {
                close(fd);
                rejected_.insert(path);
                continue;
            }
            Device device;
            device.fd = fd;
            device.path = path;
            devices_.push_back(std::move(device));
            if (grabbed_)
                take(devices_.back());
        }
        for (auto it = rejected_.begin(); it != rejected_.end();)
            it = present.count(*it) != 0 ? std::next(it) : rejected_.erase(it);
    }

    // A device another program holds already (a key remapper) is left to it:
    // its events reach nobody else, and the remapper's own device is grabbed.
    void take(Device& device) { device.grabbed = ioctl(device.fd, EVIOCGRAB, 1) == 0; }

    // Unplugged devices. The keys they held are let go of, so nothing stays down.
    void drop(const std::vector<int>& fds) {
        for (auto it = devices_.begin(); it != devices_.end();) {
            if (std::find(fds.begin(), fds.end(), it->fd) == fds.end()) {
                ++it;
                continue;
            }
            Device device = std::move(*it);
            it = devices_.erase(it);
            close(device.fd);
            for (unsigned code = 0; code < device.keys.size(); ++code) {
                if (!device.keys[code])
                    continue;
                unsigned button = 0;
                HidKey key;
                if (evdev_to_button(code, button))
                    handler_->button(button, false, grabbed_);
                else if (evdev_to_hid(code, key))
                    handler_->key(key, false, grabbed_);
            }
        }
        grab_when_idle();
    }

    // Taking the devices while a key is down would leave the computer thinking
    // it is still held, so the grab waits until nothing is pressed. Until then
    // nothing goes to the device: input never goes to both sides at once.
    void grab_when_idle() {
        if (!wanted_ || grabbed_ || any_key_held())
            return;
        bool any = false;
        for (Device& device : devices_) {
            take(device);
            any = any || device.grabbed;
        }
        if (!any) {
            wanted_ = false;
            handler_->lost();
            return;
        }
        grabbed_ = true;
    }

    void read_device(Device& device) {
        input_event events[64];
        for (;;) {
            const ssize_t got = read(device.fd, events, sizeof events);
            if (got < static_cast<ssize_t>(sizeof(input_event)))
                return;
            const size_t count = static_cast<size_t>(got) / sizeof(input_event);
            for (size_t index = 0; index < count; ++index)
                handle(device, events[index]);
        }
    }

    void handle(Device& device, const input_event& event) {
        if (event.type == EV_REL) {
            switch (event.code) {
            case REL_X:
                device.dx += event.value;
                break;
            case REL_Y:
                device.dy += event.value;
                break;
            case REL_WHEEL:
                device.wheel += event.value;
                break;
            case REL_HWHEEL:
                device.pan += event.value;
                break;
            default:
                break;
            }
        } else if (event.type == EV_SYN && event.code == SYN_REPORT) {
            if (grabbed_) {
                if (device.dx != 0.0 || device.dy != 0.0)
                    handler_->motion(device.dx, device.dy);
                if (device.wheel != 0.0 || device.pan != 0.0)
                    handler_->scroll(device.wheel, device.pan);
            }
            device.dx = device.dy = device.wheel = device.pan = 0.0;
        } else if (event.type == EV_KEY && event.value != 2) {
            // Value 2 is the kernel's key repeat.
            const bool down = event.value == 1;
            if (event.code < device.keys.size())
                device.keys[event.code] = down;
            unsigned button = 0;
            HidKey key;
            // The handler may grab or release from inside these calls.
            if (evdev_to_button(event.code, button))
                handler_->button(button, down, grabbed_);
            else if (evdev_to_hid(event.code, key))
                handler_->key(key, down, grabbed_);
            if (!down)
                grab_when_idle();
        }
    }

    CaptureHandler* handler_{};
    std::vector<Device> devices_;
    // grab() was asked for; and the devices are taken.
    bool wanted_{};
    bool grabbed_{};
    // Event nodes that are neither a mouse nor a keyboard.
    std::set<std::string> rejected_;
    TaskQueue tasks_;
    std::atomic<bool> stopping_{};
};

} // namespace

std::unique_ptr<Capture> make_evdev_capture() { return std::make_unique<EvdevCapture>(); }

} // namespace hids
