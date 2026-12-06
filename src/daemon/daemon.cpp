// SPDX-License-Identifier: MIT
#include "daemon.hpp"

#include "hid_share/ini_edit.hpp"

#include "adb.hpp"
#include "autostart.hpp"
#include "paths.hpp"
#include "store.hpp"

#include <aoahid_adb_proxy.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>

namespace hids {
namespace {

// A phone drops the first reports after its HID devices register.
constexpr double settle_seconds = 0.15;
// How often the open links are asked whether they are still there.
constexpr auto health_period = std::chrono::milliseconds(250);
// Without a USB watch (Windows, macOS) the bus is scanned this often while an
// enabled device is not open.
constexpr auto poll_period = std::chrono::seconds(3);
// A capture backend that would not start (a permission not given yet) is tried
// again this often.
constexpr auto retry_wait = std::chrono::seconds(3);
constexpr auto adb_release_wait = std::chrono::milliseconds(800);
constexpr int proxy_retries = 5;
constexpr auto proxy_retry_step = std::chrono::milliseconds(200);

// Stops the adb server so a proxy can take a phone. An elevated daemon does not
// run the adb that the user's own files name: anything the user can write
// would then run as administrator. The user stops the server instead.
bool adb_kill_server(const Config& config) {
    if (running_elevated())
        return false;
    return Adb(config.adb_path).kill_server();
}

std::string log_file() { return (std::filesystem::path(settings_dir()) / "daemon.log").string(); }

// The log is written on a thread of its own: a slow disk never holds up input.
class LogWriter {
  public:
    LogWriter() : thread_([this] { loop(); }) {}
    ~LogWriter() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            done_ = true;
        }
        wake_.notify_one();
        thread_.join();
    }
    LogWriter(const LogWriter&) = delete;
    LogWriter& operator=(const LogWriter&) = delete;

    void post(std::string line) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            lines_.push_back(std::move(line));
        }
        wake_.notify_one();
    }

  private:
    void loop() {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return done_ || !lines_.empty(); });
            std::deque<std::string> lines;
            lines.swap(lines_);
            lock.unlock();
            if (!lines.empty()) {
                std::ofstream file(log_file(), std::ios::app);
                for (const std::string& line : lines)
                    file << line << "\n";
            }
            lock.lock();
            if (done_ && lines_.empty())
                return;
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::string> lines_;
    bool done_{};
    std::thread thread_;
};

std::atomic<LogWriter*> log_writer{nullptr};

void log_line(const std::string& text) {
    const auto stamp = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char clock[16] = "";
    if (const std::tm* local = std::localtime(&stamp))
        std::strftime(clock, sizeof clock, "%H:%M:%S", local);
    std::string line = std::string(clock) + " " + text;
    std::fprintf(stderr, "hid_share: %s\n", line.c_str());
    if (LogWriter* writer = log_writer.load())
        writer->post(std::move(line));
}

// A string from outside (a USB descriptor, an error text) on one status line.
std::string one_line(std::string text) {
    for (char& c : text) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F)
            c = ' ';
    }
    return text;
}

Transport transport_of(const LinkKind link) noexcept {
    return link == LinkKind::mim ? Transport::mim : Transport::aoa;
}

std::string rest_of(std::istringstream& from) {
    std::string text;
    std::getline(from, text);
    const size_t first = text.find_first_not_of(" \t");
    const size_t last = text.find_last_not_of(" \t\r");
    return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
}

// Splits "NAME VALUE" where NAME may hold spaces: VALUE is the last word.
bool split_last(const std::string& text, std::string& name, std::string& value) {
    const size_t space = text.find_last_of(' ');
    if (space == std::string::npos)
        return false;
    name = text.substr(0, text.find_last_not_of(' ', space) + 1);
    value = text.substr(space + 1);
    return !name.empty();
}

} // namespace

Daemon::Daemon() = default;
Daemon::~Daemon() = default;

double Daemon::now() noexcept {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// ---- The main thread ----

void Daemon::post_main(std::function<void()> task) {
    const std::lock_guard<std::mutex> lock(main_mutex_);
    pending_.push_back(std::move(task));
    if (capture_ != nullptr)
        capture_->post([this] { run_pending(); });
    else
        main_wake_.notify_one();
}

void Daemon::run_pending() {
    std::vector<std::function<void()>> tasks;
    {
        const std::lock_guard<std::mutex> lock(main_mutex_);
        tasks.swap(pending_);
    }
    for (const std::function<void()>& task : tasks)
        task();
}

void Daemon::on_main(const std::function<void()>& task) {
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> finished = done->get_future();
    post_main([task, done] {
        task();
        done->set_value();
    });
    while (finished.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
        if (finished_.load(std::memory_order_acquire))
            return;
    }
}

bool Daemon::start_capture(std::unique_ptr<Capture> given) {
    for (bool first = true;; first = false) {
        if (!first) {
            const auto until = std::chrono::steady_clock::now() + retry_wait;
            std::unique_lock<std::mutex> lock(main_mutex_);
            while (!quitting_.load()) {
                if (!pending_.empty()) {
                    lock.unlock();
                    run_pending();
                    lock.lock();
                } else if (main_wake_.wait_until(lock, until) == std::cv_status::timeout) {
                    break;
                }
            }
        }
        if (quitting_.load())
            return false;
        std::unique_ptr<Capture> candidate = given != nullptr ? std::move(given) : make_capture();
        const std::string error = candidate->start(*this);
        if (error.empty()) {
            {
                const std::lock_guard<std::mutex> lock(main_mutex_);
                capture_ = std::move(candidate);
            }
            if (!capture_error_.empty() || first)
                log_line(std::string("watching the keyboard and mouse (") + capture_->name() + ")");
            capture_error_.clear();
            publish_status();
            return true;
        }
        if (capture_error_ != error)
            log_line(std::string(candidate->name()) + ": " + error);
        capture_error_ = error;
        publish_status();
    }
}

int Daemon::run(std::unique_ptr<Capture> given) {
    // The log is started over by hid_share_daemon's supervisor, once per start,
    // so a restart after a crash keeps what led to it.
    LogWriter writer;
    log_writer.store(&writer);
    log_line("hid_share daemon started");

    config_error_ = load_store(config_, &config_ignored_);
    if (!config_error_.empty())
        log_line(config_error_);
    else if (!config_ignored_.empty())
        log_line("ignored (not used by this version): " + config_ignored_);
    rebuild_devices();

    autostart_.store(autostart_enabled());
    hub_error_ = hub_.start();
    if (!hub_error_.empty())
        log_line(hub_error_);

    // Devices are found and opened whether or not the keyboard can be watched yet.
    device_thread_ = std::thread([this] { device_loop(); });
    watching_ = watch_.start([this] { request_scan(false, false); });

    const bool injected = given != nullptr;
    while (start_capture(std::move(given))) {
        run_pending();
        capture_->run();
        if (quitting_.load() || injected)
            break;
        // The system ended the capture (the session went away): start over.
        lost();
        capture_error_ = std::string(capture_->name()) + ": the capture ended";
        log_line(capture_error_);
        std::unique_ptr<Capture> old;
        {
            const std::lock_guard<std::mutex> lock(main_mutex_);
            old = std::move(capture_);
        }
        old.reset();
        publish_status();
    }

    finished_.store(true, std::memory_order_release);
    watch_.stop();
    {
        const std::lock_guard<std::mutex> lock(device_mutex_);
        stopping_ = true;
    }
    device_wake_.notify_all();
    scan_done_.notify_all();
    device_thread_.join();

    if (active_ >= 0)
        leave();
    bool any_proxy = false;
    for (Device& device : devices_) {
        any_proxy = any_proxy || device.proxy;
        close_device(device);
    }
    hub_.stop();
    // adb claims a phone only when it first appears, so its server starts over
    // to see the phones this process served.
    if (any_proxy && config_.adb_kill_server)
        adb_kill_server(config_);
    log_line("hid_share daemon stopped");
    log_writer.store(nullptr);
    return 0;
}

void Daemon::quit() {
    quitting_.store(true);
    {
        const std::lock_guard<std::mutex> lock(main_mutex_);
        if (capture_ != nullptr)
            capture_->stop();
    }
    main_wake_.notify_all();
}

// ---- Devices ----

std::string Daemon::reload() {
    Config loaded;
    std::string ignored;
    const std::string error = load_store(loaded, &ignored);
    if (!error.empty()) {
        config_error_ = error;
        publish_status();
        return "error=" + error;
    }
    if (!ignored.empty() && ignored != config_ignored_)
        log_line("ignored (not used by this version): " + ignored);
    config_ = std::move(loaded);
    config_error_.clear();
    config_ignored_ = ignored;
    rebuild_devices();
    request_scan(true, false, true);
    return "ok";
}

void Daemon::rebuild_devices() {
    config_auto_connect_.store(config_.auto_connect);
    if (active_ >= 0)
        leave();
    std::vector<Device> before = std::move(devices_);
    devices_.clear();
    ++generation_;
    for (size_t index = 0; index < config_.devices.size(); ++index) {
        const DeviceConfig& wanted = config_.devices[index];
        Device device;
        // A device that stays open as it was opened is kept open.
        for (Device& old : before) {
            if (old.link >= 0 && wanted.enabled && old.config.serial == wanted.serial &&
                old.config.link == wanted.link && old.config.mim == wanted.mim &&
                old.config.adb_proxy == wanted.adb_proxy &&
                old.adb_port == adb_port_of(config_, index)) {
                device = std::move(old);
                old.link = -1;
                break;
            }
        }
        device.config = wanted;
        device.adb_port = adb_port_of(config_, index);
        static_cast<void>(parse_hotkey(wanted.switch_key, device.switch_key));
        if (device.link < 0) {
            device.status = !wanted.enabled                  ? "turned off"
                            : wanted.link == LinkKind::unset ? "link is not set in its file"
                                                             : "not connected";
        }
        devices_.push_back(std::move(device));
    }
    for (Device& old : before)
        close_device(old);
    learning_ = -1;
    publish_status();
}

void Daemon::close_device(Device& device) {
    if (device.link >= 0)
        hub_.close(device.link);
    device.link = -1;
    device.proxy = false;
}

void Daemon::drop(const size_t index, const std::string& why) {
    Device& device = devices_[index];
    if (active_ == static_cast<int>(index))
        leave();
    close_device(device);
    device.status = why.empty() ? "disconnected" : "disconnected: " + why;
    log_line(one_line(label_of(device.config)) + ": " + one_line(device.status));
    publish_status();
}

void Daemon::request_scan(const bool phones, const bool probe_boards, const bool asked) {
    {
        const std::lock_guard<std::mutex> lock(device_mutex_);
        wake_ = true;
        asked_ = asked_ || asked;
        scan_phones_ = scan_phones_ || phones;
        probe_boards_ = probe_boards_ || probe_boards;
        ++scans_requested_;
    }
    device_wake_.notify_one();
}

void Daemon::wait_scanned() {
    std::unique_lock<std::mutex> lock(device_mutex_);
    const uint64_t target = scans_requested_;
    scan_done_.wait_for(lock, std::chrono::seconds(5),
                        [&] { return scans_finished_ >= target || stopping_; });
}

void Daemon::device_loop() {
    bool first = true;
    bool postponed = false;
    bool postponed_phones = false;
    bool postponed_asked = false;
    auto next_poll = std::chrono::steady_clock::now();
    for (;;) {
        bool woken = first;
        bool phones = false;
        bool probe = false;
        bool asked = false;
        uint64_t owed = 0;
        {
            std::unique_lock<std::mutex> lock(device_mutex_);
            if (!first)
                device_wake_.wait_for(lock, health_period, [this] { return stopping_ || wake_; });
            if (stopping_)
                return;
            woken = woken || wake_;
            wake_ = false;
            phones = scan_phones_;
            probe = probe_boards_;
            asked = asked_;
            asked_ = false;
            owed = scans_requested_;
        }
        first = false;

        struct Missing {
            size_t index;
            DeviceConfig config;
            uint16_t port;
            uint64_t generation;
        };
        std::vector<Missing> missing;
        Config config;
        bool remote = false;
        bool dropped = false;
        bool any_phone = false;
        on_main([&] {
            for (size_t index = 0; index < devices_.size(); ++index) {
                Device& device = devices_[index];
                if (device.link >= 0) {
                    hub_.check(device.link);
                    if (!hub_.alive(device.link)) {
                        drop(index, hub_.failure(device.link));
                        dropped = true;
                    }
                }
                if (device.config.enabled && device.config.link == LinkKind::aoa)
                    any_phone = true;
                if (device.link < 0 && device.config.enabled && !device.config.serial.empty() &&
                    device.config.link != LinkKind::unset)
                    missing.push_back({index, device.config, device.adb_port, generation_});
            }
            config = config_;
            remote = active_ >= 0;
        });
        if (finished_.load())
            return;

        // Without a USB watch the bus is looked at now and then while a device is missing.
        const auto clock = std::chrono::steady_clock::now();
        const bool poll =
            !watching_ && config_auto_connect_.load() && !missing.empty() && clock >= next_poll;
        if (poll)
            next_poll = clock + poll_period;
        if (!(woken || dropped || postponed || poll))
            continue;
        // A USB change, a drop or a poll looks for phones only when one is configured.
        phones = phones || postponed_phones || (any_phone && (woken || dropped || poll));
        // A scan touches every USB device; it waits while a device has the input.
        asked = asked || postponed_asked;
        if (remote) {
            postponed = true;
            postponed_phones = phones;
            postponed_asked = asked;
            continue;
        }
        postponed = postponed_phones = postponed_asked = false;
        // Without automatic connection only an asked-for scan opens a device.
        if (!config.auto_connect && !asked)
            missing.clear();
        {
            const std::lock_guard<std::mutex> lock(device_mutex_);
            scan_phones_ = false;
            probe_boards_ = false;
        }
        if (phones && config.adb_kill_server &&
            std::any_of(config.devices.begin(), config.devices.end(),
                        [](const DeviceConfig& d) { return d.enabled && d.adb_proxy; }) &&
            std::any_of(missing.begin(), missing.end(),
                        [](const Missing& m) { return m.config.adb_proxy; }) &&
            adb_kill_server(config))
            std::this_thread::sleep_for(adb_release_wait);

        ScanRequest request;
        request.phones = phones;
        request.probe_boards = probe;
        for (const DeviceConfig& device : config.devices) {
            if (device.enabled && device.link == LinkKind::mim && !device.mim.port.empty())
                request.board_ports.push_back(device.mim.port);
        }
        std::string error;
        const std::vector<TargetInfo> found = hub_.scan(request, error);

        std::vector<std::string> claimed;
        on_main([&] {
            for (size_t index = 0; index < devices_.size(); ++index) {
                Device& device = devices_[index];
                if (device.link < 0)
                    continue;
                // A phone is only looked for when phones were scanned.
                const bool present =
                    (device.config.link == LinkKind::aoa && !phones) ||
                    std::any_of(found.begin(), found.end(), [&](const TargetInfo& info) {
                        return info.serial == device.config.serial;
                    });
                if (present)
                    claimed.push_back(device.config.serial);
                else
                    drop(index, "unplugged");
            }
        });
        for (const Missing& entry : missing) {
            for (size_t index = 0; index < found.size(); ++index) {
                if (found[index].serial != entry.config.serial ||
                    found[index].transport != transport_of(entry.config.link) ||
                    std::find(claimed.begin(), claimed.end(), entry.config.serial) != claimed.end())
                    continue;
                claimed.push_back(entry.config.serial);
                Opened opened = open_device(entry.index, index, config, entry.config, entry.port);
                opened.generation = entry.generation;
                on_main([&] { install(std::move(opened)); });
                break;
            }
        }
        // What is plugged in and has no file. Phones are listed after a phone scan,
        // boards after a search; between them the last list stays.
        on_main([&] {
            std::vector<TargetInfo> unknown;
            for (const TargetInfo& info : new_) {
                const bool rescanned = info.transport == Transport::aoa ? phones : probe;
                if (!rescanned)
                    unknown.push_back(info);
            }
            for (const TargetInfo& info : found) {
                const bool rescanned = info.transport == Transport::aoa ? phones : probe;
                const bool listed =
                    std::any_of(unknown.begin(), unknown.end(),
                                [&](const TargetInfo& u) { return u.serial == info.serial; });
                if (rescanned && !listed && valid_serial(info.serial))
                    unknown.push_back(info);
            }
            std::erase_if(unknown, [&](const TargetInfo& info) {
                return find_device(config_, info.serial) < config_.devices.size() &&
                       config_.devices[find_device(config_, info.serial)].serial == info.serial;
            });
            new_ = std::move(unknown);
            if (error != scan_error_ && !error.empty())
                log_line(error);
            scan_error_ = error;
            publish_status();
        });
        {
            const std::lock_guard<std::mutex> lock(device_mutex_);
            scans_finished_ = std::max(scans_finished_, owed);
        }
        scan_done_.notify_all();
    }
}

Daemon::Opened Daemon::open_device(const size_t index, const size_t scan_index,
                                   const Config& config, const DeviceConfig& device,
                                   const uint16_t port) {
    Opened opened;
    opened.device = index;
    opened.serial = device.serial;
    opened.link = hub_.open(scan_index, device.mim, opened.note);
    if (opened.link < 0 || device.link != LinkKind::aoa || !device.adb_proxy)
        return opened;
    bool held = false;
    bool absent = false;
    int code = hub_.start_proxy(opened.link, port, held, absent);
    if (code != 0 && held && config.adb_kill_server) {
        // The adb server took the interface when the phone appeared.
        adb_kill_server(config);
        for (int attempt = 0; attempt < proxy_retries && code != 0 && held; ++attempt) {
            std::this_thread::sleep_for(proxy_retry_step);
            code = hub_.start_proxy(opened.link, port, held, absent);
        }
    }
    const std::string port_text = std::to_string(port);
    if (code == 0)
        opened.proxy = true;
    else if (code == AOAHID_ADB_PROXY_ERR_BIND)
        opened.note = "ADB: port " + port_text + " is already in use";
    else if (code == AOAHID_ADB_PROXY_ERR_INTERFACE && held)
        opened.note = running_elevated()
                          ? "ADB: the adb server holds the phone; run adb kill-server, then "
                            "rescan"
                          : "ADB: another program holds the phone's ADB interface";
    else if (code == AOAHID_ADB_PROXY_ERR_INTERFACE && absent)
        opened.note = "ADB: turn USB debugging on";
    else
        opened.note = "ADB: the proxy could not start (code " + std::to_string(code) + ")";
    return opened;
}

void Daemon::install(Opened opened) {
    const bool current = opened.generation == generation_ && opened.device < devices_.size() &&
                         devices_[opened.device].config.serial == opened.serial &&
                         devices_[opened.device].link < 0;
    if (!current) {
        if (opened.link >= 0)
            hub_.close(opened.link);
        return;
    }
    Device& device = devices_[opened.device];
    const std::string name = one_line(label_of(device.config));
    if (opened.link < 0) {
        if (device.status != opened.note)
            log_line(name + ": " + one_line(opened.note));
        device.status = opened.note;
        publish_status();
        return;
    }
    device.link = opened.link;
    device.proxy = opened.proxy;
    device.status = opened.note;
    device.ready_at = now() + settle_seconds;
    log_line(name + ": connected" +
             (opened.note.empty() ? "" : " (" + one_line(opened.note) + ")"));
    publish_status();
}

// ---- Switching ----

std::string Daemon::enter(const size_t index) {
    if (index >= devices_.size())
        return "error=no such device";
    Device& device = devices_[index];
    if (active_ == static_cast<int>(index))
        return "ok";
    if (device.link < 0 || !hub_.alive(device.link))
        return "error=" + label_of(device.config) + " is not connected";
    if (now() < device.ready_at)
        return "error=" + label_of(device.config) + " is still starting";
    if (capture_ == nullptr)
        return "error=the keyboard and mouse cannot be taken: " + capture_error_;
    if (active_ >= 0) {
        release_remote();
    } else if (!capture_->grab()) {
        return "error=the system did not give up the keyboard and mouse";
    }
    active_ = static_cast<int>(index);
    fraction_x_ = fraction_y_ = fraction_wheel_ = fraction_pan_ = 0.0;
    log_line("input -> " + one_line(label_of(device.config)));
    publish_status();
    return "ok";
}

void Daemon::leave() {
    if (active_ < 0)
        return;
    release_remote();
    active_ = -1;
    if (capture_ != nullptr)
        capture_->release();
    log_line("input -> this computer");
    publish_status();
}

void Daemon::release_remote() {
    const int active = active_;
    if (active < 0 || static_cast<size_t>(active) >= devices_.size() ||
        devices_[static_cast<size_t>(active)].link < 0) {
        sent_keys_.reset();
        sent_buttons_ = 0;
        sent_media_.clear();
        return;
    }
    Sink& sink = hub_.sink(devices_[static_cast<size_t>(active)].link);
    for (size_t usage = 0; usage < sent_keys_.size(); ++usage) {
        if (sent_keys_[usage])
            sink.key(static_cast<uint16_t>(usage), false);
    }
    for (unsigned button = 1; button <= 32; ++button) {
        if ((sent_buttons_ & (1U << (button - 1))) != 0)
            sink.button(button, false);
    }
    for (const uint16_t usage : sent_media_)
        sink.media(usage, false);
    sent_keys_.reset();
    sent_buttons_ = 0;
    sent_media_.clear();
}

bool Daemon::shortcut(const uint16_t usage, const bool down) {
    if (!down) {
        if (swallowed_ != 0 && usage == swallowed_) {
            swallowed_ = 0;
            return true;
        }
        return false;
    }
    // The next press becomes a device's shortcut. Escape alone stops waiting.
    if (learning_ >= 0) {
        const size_t index = static_cast<size_t>(learning_);
        learning_ = -1;
        swallowed_ = usage;
        if (usage == 0x29 && modifiers_ == 0) {
            publish_status();
            return true;
        }
        const std::string text = format_hotkey({modifiers_, usage});
        const std::string answer =
            index < devices_.size() ? set_device_key(index, "device", "switch_key", text) : "";
        if (answer != "ok")
            log_line("the shortcut was not saved: " + answer);
        return true;
    }
    for (size_t index = 0; index < devices_.size(); ++index) {
        const Hotkey& hotkey = devices_[index].switch_key;
        if (!hotkey.set() || hotkey.usage != usage || hotkey.modifiers != modifiers_)
            continue;
        swallowed_ = usage;
        const std::string answer =
            active_ == static_cast<int>(index) ? (leave(), std::string("ok")) : enter(index);
        if (answer != "ok")
            log_line(answer.substr(answer.find('=') + 1));
        return true;
    }
    return false;
}

void Daemon::key(const HidKey key, const bool down, const bool grabbed) {
    if (!key.media && key.usage < keys_down_.size()) {
        // Only changes count; a repeat is never a second press.
        if (keys_down_[key.usage] == down)
            return;
        keys_down_[key.usage] = down;
    }
    const uint8_t modifier = key.media ? 0 : modifier_bit(key.usage);
    if (modifier != 0) {
        // Either side's Ctrl is Ctrl, while either is held.
        const uint16_t other =
            static_cast<uint16_t>(key.usage < 0xE4 ? key.usage + 4 : key.usage - 4);
        const bool still = keys_down_[key.usage] || keys_down_[other];
        modifiers_ = static_cast<uint8_t>(still ? modifiers_ | modifier : modifiers_ & ~modifier);
    } else if (!key.media && shortcut(key.usage, down)) {
        return;
    }
    if (!grabbed || active_ < 0)
        return;
    const Device& device = devices_[static_cast<size_t>(active_)];
    if (device.link < 0)
        return;
    Sink& sink = hub_.sink(device.link);
    if (key.media) {
        const auto at = std::find(sent_media_.begin(), sent_media_.end(), key.usage);
        if (down && at == sent_media_.end())
            sent_media_.push_back(key.usage);
        else if (!down && at != sent_media_.end())
            sent_media_.erase(at);
        else
            return;
        sink.media(key.usage, down);
        return;
    }
    if (key.usage >= sent_keys_.size() || sent_keys_[key.usage] == down)
        return;
    sent_keys_[key.usage] = down;
    sink.key(key.usage, down);
}

void Daemon::button(const unsigned button, const bool down, const bool grabbed) {
    // Buttons 1 to 3 are never a shortcut: they would make the mouse unusable.
    if (button >= 4 && button <= 8 && shortcut(static_cast<uint16_t>(hotkey_button + button), down))
        return;
    if (!grabbed || active_ < 0 || button < 1 || button > mouse_buttons)
        return;
    const Device& device = devices_[static_cast<size_t>(active_)];
    if (device.link < 0)
        return;
    const uint32_t bit = 1U << (button - 1);
    if (((sent_buttons_ & bit) != 0) == down)
        return;
    sent_buttons_ = down ? sent_buttons_ | bit : sent_buttons_ & ~bit;
    hub_.sink(device.link).button(button, down);
}

void Daemon::motion(const double dx, const double dy) {
    if (active_ < 0)
        return;
    const Device& device = devices_[static_cast<size_t>(active_)];
    if (device.link < 0)
        return;
    fraction_x_ += dx;
    fraction_y_ += dy;
    const double whole_x = std::trunc(fraction_x_);
    const double whole_y = std::trunc(fraction_y_);
    fraction_x_ -= whole_x;
    fraction_y_ -= whole_y;
    if (whole_x != 0.0 || whole_y != 0.0)
        hub_.sink(device.link).move(static_cast<int32_t>(whole_x), static_cast<int32_t>(whole_y));
}

void Daemon::scroll(const double wheel, const double pan) {
    if (active_ < 0)
        return;
    const Device& device = devices_[static_cast<size_t>(active_)];
    if (device.link < 0)
        return;
    fraction_wheel_ += wheel;
    fraction_pan_ += pan;
    const double whole_wheel = std::trunc(fraction_wheel_);
    const double whole_pan = std::trunc(fraction_pan_);
    fraction_wheel_ -= whole_wheel;
    fraction_pan_ -= whole_pan;
    if (whole_wheel != 0.0 || whole_pan != 0.0)
        hub_.sink(device.link)
            .scroll(static_cast<int32_t>(whole_wheel), static_cast<int32_t>(whole_pan));
}

void Daemon::lost() {
    if (active_ < 0)
        return;
    // The system took the input back already; only the device is tidied.
    release_remote();
    active_ = -1;
    log_line("the system took the keyboard and mouse back");
    publish_status();
}

// ---- Files ----

std::string Daemon::set_device_key(const size_t index, const std::string& section,
                                   const std::string& key, const std::string& value) {
    if (index >= config_.devices.size())
        return "error=no such device";
    // The file is changed one line at a time, so what the user wrote stays.
    const std::string path = device_file_path(config_.devices[index].serial);
    std::string text;
    if (!read_file(path, text))
        text = format_device(config_.devices[index]);
    IniText ini(text);
    ini.set(section, key, value);
    DeviceConfig check;
    if (const std::string problem = parse_device(ini.str(), check); !problem.empty())
        return "error=" + problem;
    // A file may leave the serial out: its name says it (as load_store reads it).
    if (check.serial.empty())
        check.serial = config_.devices[index].serial;
    Config next = config_;
    next.devices[index] = check;
    if (const std::string problem = validate_config(next); !problem.empty())
        return "error=" + problem;
    if (!write_file(path, ini.str()))
        return "error=" + path + " could not be written";
    return reload();
}

std::string Daemon::add_command(const std::string& serial) {
    const auto plugged = std::find_if(
        new_.begin(), new_.end(), [&](const TargetInfo& info) { return info.serial == serial; });
    if (plugged == new_.end())
        return "error=no new device with that serial is plugged in";
    DeviceConfig device;
    device.serial = serial;
    device.link = plugged->transport == Transport::mim ? LinkKind::mim : LinkKind::aoa;
    if (device.link == LinkKind::mim)
        device.mim.port = plugged->detail;
    device.switch_key = free_switch_key(config_);
    Config next = config_;
    next.devices.push_back(device);
    if (const std::string problem = validate_config(next); !problem.empty())
        return "error=" + problem;
    std::filesystem::create_directories(devices_dir());
    if (!write_file(device_file_path(serial), format_device(device)))
        return "error=the device's file could not be written";
    log_line("added " + serial);
    return reload();
}

std::string Daemon::forget_command(const std::string& name) {
    const size_t index = find_device(config_, name);
    if (index >= config_.devices.size())
        return "error=no such device";
    std::error_code error;
    std::filesystem::remove(device_file_path(config_.devices[index].serial), error);
    if (error)
        return "error=" + error.message();
    log_line("forgot " + config_.devices[index].serial);
    return reload();
}

// ---- Status ----

void Daemon::publish_status() {
    std::ostringstream out;
    if (capture_ != nullptr)
        out << "capture=" << capture_->name() << "\n";
    if (!capture_error_.empty())
        out << "capture_error=" << one_line(capture_error_) << "\n";
    if (!hub_error_.empty())
        out << "usb_error=" << one_line(hub_error_) << "\n";
    if (!config_error_.empty())
        out << "config_error=" << one_line(config_error_) << "\n";
    if (!config_ignored_.empty())
        out << "config_ignored=" << one_line(config_ignored_) << "\n";
    if (!scan_error_.empty())
        out << "scan_error=" << one_line(scan_error_) << "\n";
    if (learning_ >= 0 && static_cast<size_t>(learning_) < devices_.size())
        out << "learning=" << devices_[static_cast<size_t>(learning_)].config.serial << "\n";
    out << "settings=" << one_line(settings_dir()) << "\n";
    out << "auto_connect=" << (config_.auto_connect ? "yes" : "no") << "\n";
    for (const TargetInfo& info : new_) {
        out << "new." << info.serial << "=" << one_line(info.product) << "\n";
        out << "new_link." << info.serial << "="
            << (info.transport == Transport::mim ? "mim" : "aoa") << "\n";
    }
    const int active = active_;
    for (size_t index = 0; index < devices_.size(); ++index) {
        const Device& device = devices_[index];
        if (device.config.serial.empty())
            continue;
        const std::string prefix = "device." + device.config.serial + ".";
        out << prefix << "name=" << one_line(label_of(device.config)) << "\n";
        out << prefix << "link="
            << (device.config.link == LinkKind::mim   ? "mim"
                : device.config.link == LinkKind::aoa ? "aoa"
                                                      : "")
            << "\n";
        out << prefix << "enabled=" << (device.config.enabled ? "yes" : "no") << "\n";
        out << prefix << "state="
            << (active == static_cast<int>(index) ? "active"
                : device.link >= 0                ? "connected"
                : !device.config.enabled          ? "off"
                                                  : "absent")
            << "\n";
        out << prefix << "switch_key=" << device.config.switch_key << "\n";
        if (!device.status.empty())
            out << prefix << "status=" << one_line(device.status) << "\n";
        if (device.proxy)
            out << prefix << "adb=127.0.0.1:" << device.adb_port << "\n";
    }
    const std::lock_guard<std::mutex> lock(view_mutex_);
    view_ = out.str();
}

std::string Daemon::render_status() {
    std::string view;
    {
        const std::lock_guard<std::mutex> lock(view_mutex_);
        view = view_;
    }
    const int active = active_.load();
    std::string head = "protocol=4\nstate=";
    head += active >= 0 ? "device\n" : "pc\n";
    head += autostart_.load() ? "autostart=yes\n" : "autostart=no\n";
    return head + view;
}

std::string Daemon::command(const std::string& line) {
    std::istringstream words(line);
    std::string verb;
    words >> verb;
    if (verb == "quit") {
        quit();
        return "ok";
    }
    if (verb == "status")
        return render_status();
    if (verb == "autostart") {
        std::string value;
        words >> value;
        if (value != "on" && value != "off")
            return "error=autostart on|off";
        const std::lock_guard<std::mutex> lock(autostart_mutex_);
        const std::string error = set_autostart(value == "on");
        autostart_.store(autostart_enabled());
        if (!error.empty()) {
            log_line("start at login: " + one_line(error));
            return "error=" + one_line(error);
        }
        log_line(value == "on" ? "starts at login" : "no longer starts at login");
        return "ok";
    }

    std::string answer = "error=unknown command";
    const std::string rest = rest_of(words);
    on_main([&] {
        if (verb == "switch") {
            const size_t index = find_device(config_, rest);
            answer =
                active_ == static_cast<int>(index) ? (leave(), std::string("ok")) : enter(index);
        } else if (verb == "pc") {
            leave();
            answer = "ok";
        } else if (verb == "learn") {
            const size_t index = find_device(config_, rest);
            if (rest == "cancel") {
                learning_ = -1;
                answer = "ok";
            } else if (index >= devices_.size()) {
                answer = "error=no such device";
            } else if (capture_ == nullptr) {
                answer = "error=the keyboard cannot be watched: " + capture_error_;
            } else {
                learning_ = static_cast<int>(index);
                answer = "ok";
            }
            publish_status();
        } else if (verb == "key" || verb == "enable") {
            // "key NAME COMBO" (COMBO "none" clears it), "enable NAME on|off".
            std::string name;
            std::string value;
            if (!split_last(rest, name, value)) {
                answer = verb == "key" ? "error=key NAME COMBO|none" : "error=enable NAME on|off";
            } else {
                const size_t index = find_device(config_, name);
                if (verb == "key")
                    answer =
                        set_device_key(index, "device", "switch_key", value == "none" ? "" : value);
                else
                    answer = set_device_key(index, "device", "enabled",
                                            value == "on" ? "true" : "false");
            }
        } else if (verb == "add") {
            answer = add_command(rest);
        } else if (verb == "forget") {
            answer = forget_command(rest);
        } else if (verb == "autoconnect") {
            if (rest != "on" && rest != "off") {
                answer = "error=autoconnect on|off";
            } else {
                std::string text;
                if (!read_file(config_file_path(), text))
                    text = format_globals(config_);
                IniText ini(text);
                ini.set("daemon", "auto_connect", rest == "on" ? "true" : "false");
                answer = write_file(config_file_path(), ini.str())
                             ? reload()
                             : "error=" + config_file_path() + " could not be written";
                if (answer == "ok")
                    log_line(rest == "on" ? "known devices connect automatically"
                                          : "devices connect only when asked");
            }
        } else if (verb == "rescan") {
            request_scan(true, true, true);
            answer = "ok";
        } else if (verb == "reload") {
            answer = reload();
        }
    });
    // What these change is seen by the next status once a scan has run.
    if (answer == "ok" && (verb == "rescan" || verb == "add" || verb == "reload" ||
                           verb == "enable" || verb == "forget" || verb == "autoconnect"))
        wait_scanned();
    return answer;
}

} // namespace hids
