// SPDX-License-Identifier: MIT
#pragma once

#include "hid_share/config.hpp"
#include "hid_share/keymap.hpp"
#include "hid_share/scroll.hpp"

#include "capture.hpp"
#include "hub.hpp"
#include "usb_watch.hpp"

#include <atomic>
#include <bitset>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hids {

// Ties the capture backend, the devices and the USB output together. Its state
// is touched only on one thread (the capture thread, or the thread waiting for a
// backend to start); other threads hand work to it with on_main().
class Daemon final : public CaptureHandler {
  public:
    Daemon();
    ~Daemon() override;

    // Runs until quit() or a signal. Returns the process exit code. A test passes
    // its own capture backend.
    int run(std::unique_ptr<Capture> capture = nullptr);
    void quit();

    // Executes one control command (docs/USAGE.md) and returns its answer. Called
    // from the control thread.
    [[nodiscard]] std::string command(const std::string& line);

    void motion(double dx, double dy) override;
    void scroll(double wheel, double pan) override;
    void button(unsigned button, bool down, bool grabbed) override;
    void key(HidKey key, bool down, bool grabbed) override;
    void lost() override;

  private:
    struct Device {
        DeviceConfig config;
        Hotkey switch_key;
        uint16_t adb_port{};
        int link{-1};
        bool proxy{};
        std::string status;
        // Input is taken once the phone has registered its HID devices.
        double ready_at{};
    };
    struct Opened {
        size_t device{};
        uint64_t generation{};
        std::string serial;
        int link{-1};
        bool proxy{};
        std::string note;
    };

    void on_main(const std::function<void()>& task);
    void post_main(std::function<void()> task);
    void run_pending();
    // Starts the backend, trying again every few seconds and running posted work
    // meanwhile. False when a quit came first.
    [[nodiscard]] bool start_capture(std::unique_ptr<Capture> given);

    [[nodiscard]] std::string reload();
    void rebuild_devices();
    void device_loop();
    [[nodiscard]] Opened open_device(size_t index, size_t scan_index, const Config& config,
                                     const DeviceConfig& device, uint16_t port);
    void install(Opened opened);
    void drop(size_t index, const std::string& why);
    void close_device(Device& device);

    // Moves the input to a device, or back to the computer.
    [[nodiscard]] std::string enter(size_t index);
    void leave();
    // Lets go, on the device that has the input, of every key and button sent to it.
    void release_remote();
    // A key or a mouse button (as hotkey_button + n): true when it was a shortcut.
    bool shortcut(uint16_t usage, bool down);
    [[nodiscard]] std::string set_device_key(size_t index, const std::string& section,
                                             const std::string& key, const std::string& value);

    [[nodiscard]] std::string add_command(const std::string& serial);
    [[nodiscard]] std::string forget_command(const std::string& name);

    // A scan that looks for phones too (asked for by the user or a command), and
    // one that searches the serial ports for boards. A USB change asks for neither.
    void request_scan(bool phones, bool probe_boards, bool asked = false);
    void wait_scanned();
    void publish_status();
    [[nodiscard]] std::string render_status();
    [[nodiscard]] static double now() noexcept;

    Config config_;
    std::string config_error_;
    std::string config_ignored_;
    std::vector<Device> devices_;
    uint64_t generation_{};

    Hub hub_;
    std::string hub_error_;
    std::unique_ptr<Capture> capture_;
    // Why the capture backend is not running; empty while it is.
    std::string capture_error_;
    std::mutex main_mutex_;
    std::condition_variable main_wake_;
    std::vector<std::function<void()>> pending_;

    std::atomic<int> active_{-1};
    uint8_t modifiers_{};
    // Keys and buttons held, as seen; and those sent to the device with the input.
    std::bitset<256> keys_down_{};
    std::bitset<256> sent_keys_{};
    uint32_t sent_buttons_{};
    std::vector<uint16_t> sent_media_;
    // The non-modifier key or button of a shortcut that is held: its release is
    // the shortcut's too, and goes nowhere.
    uint16_t swallowed_{};
    double fraction_x_{};
    double fraction_y_{};
    Notches wheel_;
    Notches pan_;
    // The device whose shortcut the next key press becomes; -1 when none.
    int learning_{-1};

    std::vector<TargetInfo> new_;
    std::string scan_error_;

    std::mutex view_mutex_;
    std::string view_;

    UsbWatch watch_;
    // Devices coming and going are told by watch_ (Linux); elsewhere the bus is polled.
    bool watching_{};
    std::thread device_thread_;
    std::mutex device_mutex_;
    std::condition_variable device_wake_;
    std::condition_variable scan_done_;
    uint64_t scans_requested_{};
    uint64_t scans_finished_{};
    bool wake_{};
    bool scan_phones_{};
    bool probe_boards_{};
    // A scan the user asked for: it opens devices even without auto_connect.
    bool asked_{};
    bool stopping_{};
    std::atomic<bool> config_auto_connect_{true};

    // Whether this program starts at login; asked once, then changed by `autostart`.
    std::atomic<bool> autostart_{};
    std::mutex autostart_mutex_;

    std::atomic<bool> quitting_{};
    std::atomic<bool> finished_{};
};

} // namespace hids
