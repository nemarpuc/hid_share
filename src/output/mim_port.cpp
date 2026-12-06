// SPDX-License-Identifier: MIT
// A microcontroller board on a serial port, through libmimusb. The board
// presents a mouse, a keyboard and media keys to its own target as one USB device.
#include "port.hpp"

#include <mimusb.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace hids {
namespace {

static_assert(baud_fastest == MIMUSB_BAUD_FASTEST);

// This application's waits, in milliseconds.
constexpr uint32_t discover_timeout_ms = 50U;
constexpr uint32_t handshake_timeout_ms = 500U;
constexpr uint32_t link_timeout_ms = 1000U;
constexpr uint32_t reconnect_timeout_ms = 3000U;
constexpr uint32_t drain_timeout_ms = 1000U;
constexpr uint32_t ready_timeout_ms = 5000U;
constexpr uint32_t drain_deadline_ms = 600U;
// No report may be dropped: an IN endpoint waits for room, with this many queued.
constexpr uint8_t endpoint_queue_depth = 4U;
constexpr uint16_t hid_1_11 = 0x0111;

// Consumer page usages the toggle Node declares; the same list as the phone side.
constexpr uint16_t media_usages[] = {0x00B5, 0x00B6, 0x00B7, 0x00CD, 0x00E2, 0x00E9, 0x00EA,
                                     0x0223, 0x0224, 0x0238, 0x0201, 0x006F, 0x0070};

mimusb_integer_field field(const int32_t minimum, const int32_t maximum,
                           const uint32_t bits) noexcept {
    mimusb_integer_field value{};
    value.logical_minimum = minimum;
    value.logical_maximum = maximum;
    value.bit_width = bits;
    return value;
}

mimusb_hid_function hid_function() noexcept {
    mimusb_hid_function function{};
    function.bcd_hid = hid_1_11;
    return function;
}

mimusb_result create_mouse(mimusb_spec** spec) noexcept {
    mimusb_mouse_options options{};
    options.struct_size = static_cast<uint32_t>(sizeof(options));
    options.function = hid_function();
    options.button_count = mouse_buttons;
    options.x = field(-32767, 32767, 16);
    options.y = field(-32767, 32767, 16);
    options.enable_wheel = 1U;
    options.wheel = field(-127, 127, 8);
    options.enable_pan = 1U;
    options.pan = field(-127, 127, 8);
    return mimusb_spec_create_mouse(&options, spec);
}

mimusb_result create_keyboard(mimusb_spec** spec) noexcept {
    mimusb_keyboard_options options{};
    options.struct_size = static_cast<uint32_t>(sizeof(options));
    options.function = hid_function();
    options.usage_minimum = 0x04;
    options.usage_maximum = 0xDD;
    return mimusb_spec_create_keyboard(&options, spec);
}

mimusb_result create_toggle(mimusb_spec** spec) noexcept {
    mimusb_toggle_options options{};
    options.struct_size = static_cast<uint32_t>(sizeof(options));
    options.function = hid_function();
    options.application_page = 0x0CU;  // Consumer
    options.application_usage = 0x01U; // Consumer Control
    options.field_page = 0x0CU;
    static const mimusb_usage_semantic semantics[] = {
        MIMUSB_USAGE_ONE_SHOT,  MIMUSB_USAGE_ONE_SHOT,          MIMUSB_USAGE_ONE_SHOT,
        MIMUSB_USAGE_ONE_SHOT,  MIMUSB_USAGE_ON_OFF_MAINTAINED, MIMUSB_USAGE_RETRIGGER,
        MIMUSB_USAGE_RETRIGGER, MIMUSB_USAGE_ONE_SHOT,          MIMUSB_USAGE_ONE_SHOT,
        MIMUSB_USAGE_ONE_SHOT,  MIMUSB_USAGE_SELECTOR_BITMAP,   MIMUSB_USAGE_RETRIGGER,
        MIMUSB_USAGE_RETRIGGER};
    static const char* types[] = {"EV_KEY", "EV_KEY", "EV_KEY", "EV_KEY", "EV_KEY",
                                  "EV_KEY", "EV_KEY", "EV_KEY", "EV_KEY", "EV_REL",
                                  "EV_KEY", "EV_KEY", "EV_KEY"};
    static const char* codes[] = {
        "KEY_NEXTSONG", "KEY_PREVIOUSSONG", "KEY_STOPCD",        "KEY_PLAYPAUSE", "KEY_MUTE",
        "KEY_VOLUMEUP", "KEY_VOLUMEDOWN",   "KEY_HOMEPAGE",      "KEY_BACK",      "REL_HWHEEL",
        "KEY_NEW",      "KEY_BRIGHTNESSUP", "KEY_BRIGHTNESSDOWN"};
    static_assert(std::size(semantics) == std::size(media_usages) &&
                  std::size(types) == std::size(media_usages) &&
                  std::size(codes) == std::size(media_usages));
    options.allowed_usages = media_usages;
    options.allowed_usage_count = std::size(media_usages);
    options.usage_semantics = semantics;
    options.expected_linux_event_types = types;
    options.expected_linux_codes = codes;
    return mimusb_spec_create_toggle(&options, spec);
}

std::string describe(const mimusb_result result) {
    const mimusb_error_detail* detail = mimusb_last_error();
    // Copy the borrowed strings before mimusb_result_name() replaces them.
    const std::string field_name =
        detail != nullptr && detail->field != nullptr ? detail->field : "no field";
    const std::string reason =
        detail != nullptr && detail->reason != nullptr ? detail->reason : "no detail";
    return std::string(mimusb_result_name(result)) + " (" + field_name + ": " + reason + ")";
}

bool port_exists(const std::string& path) {
#ifdef _WIN32
    // A COM port that is plugged in has a DOS device name ("COM5", also given
    // as \\\\.\\COM5). Opening one that is not would wait for the handshake
    // timeout on every scan.
    std::string name = path;
    const size_t cut = name.find_last_of('\\');
    if (cut != std::string::npos)
        name = name.substr(cut + 1);
    char target[512];
    return !name.empty() && QueryDosDeviceA(name.c_str(), target, sizeof target) != 0;
#else
    // Only a character device is a serial port; opening a FIFO would wait for ever.
    struct stat info{};
    return stat(path.c_str(), &info) == 0 && S_ISCHR(info.st_mode);
#endif
}

// The serial ports the open boards hold. Probing one of them would send a
// message into a running link.
struct Registry {
    std::mutex lock;
    std::vector<std::string> open;

    void add(const std::string& path) {
        const std::lock_guard<std::mutex> guard(lock);
        open.push_back(path);
    }
    void remove(const std::string& path) {
        const std::lock_guard<std::mutex> guard(lock);
        const auto at = std::find(open.begin(), open.end(), path);
        if (at != open.end())
            open.erase(at);
    }
    [[nodiscard]] std::vector<std::string> held() {
        const std::lock_guard<std::mutex> guard(lock);
        return open;
    }
};

class MimPort final : public Port {
  public:
    MimPort(mimusb_device* device, std::string path, std::shared_ptr<Registry> registry)
        : device_(device), path_(std::move(path)), registry_(std::move(registry)) {
        waits_.struct_size = static_cast<uint32_t>(sizeof(waits_));
        waits_.control_timeout_ms = link_timeout_ms;
        waits_.reconnect_timeout_ms = reconnect_timeout_ms;
        registry_->add(path_);
    }
    ~MimPort() override {
        close();
        registry_->remove(path_);
    }

    [[nodiscard]] bool mouse_move(const int32_t dx, const int32_t dy) override {
        return ok(mimusb_mouse_move(nodes_[node_mouse], dx, dy));
    }
    [[nodiscard]] bool mouse_scroll(const int32_t wheel, const int32_t pan) override {
        return ok(mimusb_mouse_scroll(nodes_[node_mouse], wheel, pan));
    }
    [[nodiscard]] bool button(const unsigned button, const bool down) override {
        return ok(mimusb_mouse_button(nodes_[node_mouse], button, down ? 1U : 0U));
    }
    [[nodiscard]] bool key(const uint16_t usage, const bool down) override {
        return ok(mimusb_keyboard_key(nodes_[node_keyboard], usage, down ? 1U : 0U));
    }
    [[nodiscard]] bool media(const uint16_t usage, const bool down) override {
        return ok(mimusb_toggle_usage(nodes_[node_media], usage, down ? 1U : 0U));
    }

    [[nodiscard]] bool flush(const uint8_t nodes) override {
        // Queue every Node's report before waiting on any, so they overlap on the wire.
        for (size_t kind = 0; kind < node_kinds; ++kind) {
            if ((nodes & node_bit(static_cast<NodeKind>(kind))) != 0 &&
                !ok(mimusb_node_submit(nodes_[kind], link_timeout_ms)))
                return false;
        }
        for (size_t kind = 0; kind < node_kinds; ++kind) {
            // Also sends the fragments a large move still owes.
            if ((nodes & node_bit(static_cast<NodeKind>(kind))) != 0 &&
                !ok(mimusb_node_submit_blocking(nodes_[kind], drain_deadline_ms)))
                return false;
        }
        return true;
    }

    // Opens the three Nodes in one batch (one attach), on interfaces 0, 1 and 2.
    [[nodiscard]] bool open_nodes() {
        mimusb_board_limits board{};
        board.struct_size = static_cast<uint32_t>(sizeof(board));
        if (!ok(mimusb_device_limits(device_, &board)))
            return false;
        if (board.max_endpoint_number < node_kinds) {
            error_ = "the board has too few endpoints for a mouse, a keyboard and media keys";
            return false;
        }
        if (!ok(mimusb_device_batch_begin(device_)))
            return false;
        for (size_t kind = 0; kind < node_kinds; ++kind) {
            mimusb_spec* spec = nullptr;
            mimusb_result result = MIMUSB_OK;
            switch (static_cast<NodeKind>(kind)) {
            case node_mouse:
                result = create_mouse(&spec);
                break;
            case node_keyboard:
                result = create_keyboard(&spec);
                break;
            case node_media:
                result = create_toggle(&spec);
                break;
            }
            if (!ok(result))
                return false;
            mimusb_placed_endpoint endpoint{};
            endpoint.role = MIMUSB_ROLE_HID_IN;
            endpoint.endpoint.address = static_cast<uint8_t>(0x81U + kind);
            endpoint.endpoint.transfer_type = MIMUSB_TRANSFER_INTERRUPT;
            endpoint.endpoint.interval = 1; // 1 ms
            endpoint.endpoint.max_packet_size =
                static_cast<uint16_t>(std::min<uint32_t>(64U, board.max_endpoint_bytes));
            endpoint.endpoint.policy.on_full = MIMUSB_FULL_WAIT;
            endpoint.endpoint.policy.depth = endpoint_queue_depth;
            mimusb_node_placement placement;
            mimusb_node_placement_init(&placement);
            placement.first_interface = static_cast<uint8_t>(kind);
            placement.endpoints = &endpoint;
            placement.endpoint_count = 1;
            result = mimusb_node_open(device_, spec, &placement, &waits_, &nodes_[kind]);
            mimusb_spec_release(spec);
            if (!ok(result)) {
                nodes_[kind] = nullptr;
                return false;
            }
        }
        if (!ok(mimusb_device_batch_end(device_, &waits_)))
            return false;
        return ok(mimusb_device_wait_ready(device_, ready_timeout_ms));
    }

    [[nodiscard]] int start_proxy(uint16_t, bool& held, bool& absent) override {
        held = absent = false;
        return proxy_refused;
    }
    void stop_proxy() override {}

    void close() override {
        // The first close consumes the Device and its Nodes for every result.
        if (device_ != nullptr)
            static_cast<void>(mimusb_device_close(device_, link_timeout_ms, drain_timeout_ms));
        device_ = nullptr;
        nodes_ = {};
    }

    [[nodiscard]] std::string error() const override { return error_; }

    // The serial port going away is only learned of by asking.
    [[nodiscard]] bool healthy() override {
        return device_ == nullptr || ok(mimusb_device_latched_error(device_));
    }

  private:
    [[nodiscard]] bool ok(const mimusb_result result) {
        if (result == MIMUSB_OK)
            return true;
        error_ = describe(result);
        return false;
    }

    mimusb_device* device_;
    std::string path_;
    std::shared_ptr<Registry> registry_;
    mimusb_commit_timeouts waits_{};
    std::array<mimusb_node*, node_kinds> nodes_{};
    std::string error_;
};

class MimBackend final : public Backend {
  public:
    [[nodiscard]] const char* name() const noexcept override { return "boards (MIM)"; }
    [[nodiscard]] std::string start() override { return {}; }
    void stop() override { listed_.clear(); }

    [[nodiscard]] std::vector<TargetInfo> scan(const ScanRequest& request,
                                               std::string& error) override {
        const std::vector<std::string> held = registry_->held();
        if (request.probe_boards)
            probe(error);
        // The boards the last search found, the ports of known boards and the
        // open boards, once each, where they exist.
        std::vector<Listed> all = found_;
        for (const std::string& path : request.board_ports)
            all.push_back({path, {}});
        for (const std::string& path : held)
            all.push_back({path, {}});
        listed_.clear();
        std::vector<TargetInfo> targets;
        for (const Listed& each : all) {
            const bool again =
                std::find(listed_.begin(), listed_.end(), each.path) != listed_.end();
            const bool holding = std::find(held.begin(), held.end(), each.path) != held.end();
            if (again || (!holding && !port_exists(each.path)))
                continue;
            listed_.push_back(each.path);
            TargetInfo info;
            info.transport = Transport::mim;
            info.serial = mim_serial_of(each.path);
            info.product = each.description.empty() ? each.path : each.description;
            info.detail = each.path;
            targets.push_back(std::move(info));
        }
        return targets;
    }

    [[nodiscard]] std::unique_ptr<Port> open(const size_t index, const int, const MimDevice& mim,
                                             std::string& error) override {
        if (index >= listed_.size()) {
            error = "the board is not in the last scan";
            return nullptr;
        }
        const std::string& path = listed_[index];
        mimusb_device_config device{};
        mimusb_device_config_init(&device);
        device.transport.baud_rate = mim.baud;
        device.transport.handshake_timeout_ms = handshake_timeout_ms;
        device.transport.maximum_report_bytes = MIMUSB_HOST_MAX_REPORT_BYTES;
        // The Linux HID parser limits of libmimusb's README.
        device.target.linux_hid.descriptor_bytes = 4096;
        device.target.linux_hid.fields_per_report = 256;
        device.target.linux_hid.global_stack_depth = 4;
        device.target.linux_hid.report_size_bits = 256;
        device.target.linux_hid.usages = 12288;
        device.target.linux_hid.report_data_bits = 65528;
        device.transport.validate_reports = 0U;
        device.transport.keep_attached = 0U;
        device.transport.log_level = MIMUSB_LOG_DISABLED;
        device.usb_device.vendor_id = mim.vendor_id;
        device.usb_device.product_id = mim.product_id;
        device.usb_device.bcd_device = 0x0100;
        device.usb_device.bcd_usb = 0x0200;
        device.usb_device.ep0_max_packet_size = 64;
        device.usb_device.language_id = 0x0409; // English (United States)
        device.usb_device.manufacturer = mim.manufacturer.c_str();
        device.usb_device.product = mim.product.c_str();
        device.usb_device.serial = mim.serial.empty() ? nullptr : mim.serial.c_str();
        // Each interface says its own class (USB 2.0 9.6.1).
        device.usb_device.device_class = 0;
        device.usb_device.device_subclass = 0;
        device.usb_device.device_protocol = 0;
        device.usb_config.configuration_value = 1;
        device.usb_config.bm_attributes = 0x80; // bus powered (USB 2.0 9.6.3)
        device.usb_config.bmax_power = 50;      // 100 mA, in units of 2 mA

        mimusb_device* opened = nullptr;
        mimusb_result result = mimusb_device_open(path.c_str(), &device, &opened);
        if (result == MIMUSB_ERR_OVERFLOW) {
            // A board that holds smaller reports (a full-speed chip) is asked for its limit.
            const uint32_t limit = board_report_limit(path, device);
            if (limit != 0U) {
                device.transport.maximum_report_bytes = limit;
                result = mimusb_device_open(path.c_str(), &device, &opened);
            }
        }
        if (result != MIMUSB_OK) {
            error = "the board could not be opened: " + describe(result);
            return nullptr;
        }
        auto port = std::make_unique<MimPort>(opened, path, registry_);
        if (!port->open_nodes()) {
            error = "the input devices could not be registered: " + port->error();
            return nullptr;
        }
        return port;
    }

  private:
    [[nodiscard]] static uint32_t board_report_limit(const std::string& path,
                                                     mimusb_device_config config) {
        config.transport.maximum_report_bytes = 1U;
        mimusb_device* probe = nullptr;
        if (mimusb_device_open(path.c_str(), &config, &probe) != MIMUSB_OK)
            return 0U;
        mimusb_board_limits limits{};
        limits.struct_size = static_cast<uint32_t>(sizeof(limits));
        const bool known = mimusb_device_limits(probe, &limits) == MIMUSB_OK;
        static_cast<void>(mimusb_device_close(probe, link_timeout_ms, drain_timeout_ms));
        if (!known)
            return 0U;
        return std::min<uint32_t>(limits.max_report_bytes, MIMUSB_HOST_MAX_REPORT_BYTES);
    }

    struct Listed {
        std::string path;
        std::string description;
    };

    // Sends a message to every serial port that could be a board.
    void probe(std::string& error) {
        found_.clear();
        mimusb_discovery* discovery = nullptr;
        const mimusb_result result = mimusb_discover(discover_timeout_ms, &discovery);
        if (result != MIMUSB_OK) {
            error = "the search for boards failed: " + describe(result);
            return;
        }
        const size_t count = mimusb_discovery_count(discovery);
        for (size_t index = 0; index < count; ++index) {
            const mimusb_device_info* info = mimusb_discovery_get(discovery, index);
            if (info == nullptr || info->port_name[0] == '\0')
                continue;
            std::string text = info->description;
            text += " (firmware " + std::to_string(info->version_major) + "." +
                    std::to_string(info->version_minor) + "." +
                    std::to_string(info->version_patch) + ")";
            if (!info->firmware_compatible)
                text += ": flash the libmimusb " + std::to_string(MIMUSB_VERSION_MAJOR) + "." +
                        std::to_string(MIMUSB_VERSION_MINOR) + " firmware";
            found_.push_back({info->port_name, std::move(text)});
        }
        mimusb_discovery_destroy(discovery);
    }

    std::shared_ptr<Registry> registry_ = std::make_shared<Registry>();
    std::vector<Listed> found_;
    std::vector<std::string> listed_;
};

} // namespace

std::unique_ptr<Backend> make_mim_backend() { return std::make_unique<MimBackend>(); }

} // namespace hids
