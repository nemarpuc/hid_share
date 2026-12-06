// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hids {

// More devices than this are refused wherever a config is read.
inline constexpr size_t max_devices = 64;

// How a device is reached: a phone over Android Open Accessory, or a
// microcontroller board (libmimusb) on a serial port.
enum class LinkKind { unset, aoa, mim };

// libmimusb's MIMUSB_BAUD_FASTEST: the fastest rate the board and its adapter carry.
inline constexpr uint32_t baud_fastest = 0xFFFFFFFFU;

// What a board announces to the other computer. Every member has a working value;
// a device file only needs the lines it changes.
struct MimDevice {
    // The serial port, as the operating system names it.
    std::string port;
    uint32_t baud{baud_fastest};
    // pid.codes test ids (https://pid.codes/1209/0001/): fine for your own machines.
    uint16_t vendor_id{0x1209};
    uint16_t product_id{0x0001};
    std::string manufacturer{"hid_share"};
    std::string product{"hid_share"};
    // Empty: no serial number.
    std::string serial;

    [[nodiscard]] bool operator==(const MimDevice&) const = default;
};

// One device: one file under device/, named after its serial.
struct DeviceConfig {
    std::string serial;
    // What it is called; the serial when empty.
    std::string name;
    // False: it is left alone, plugged in or not.
    bool enabled{true};
    LinkKind link{LinkKind::unset};
    // Moves the keyboard and mouse to this device, and back when it has them.
    std::string switch_key;
    MimDevice mim;
    // Serve the phone's ADB interface on 127.0.0.1:adb_port (0: the next free
    // port from [adb] first_port).
    bool adb_proxy{};
    uint16_t adb_port{};
};

struct Config {
    // Connect a device that has a file as soon as it is found (also right after
    // login); off, only when a scan is asked for.
    bool auto_connect{true};
    // Stop a running adb server that holds a phone's ADB interface.
    bool adb_kill_server{true};
    // The adb program; empty looks it up on PATH.
    std::string adb_path;
    uint16_t adb_first_port{6555};

    std::vector<DeviceConfig> devices;
};

// A serial names a file and a status key: letters, digits and `- _ .`, at most
// 64, not starting with a dot, and not a name Windows keeps for devices.
[[nodiscard]] bool valid_serial(std::string_view text) noexcept;
// Well-formed UTF-8 on one line, without `=`, `;` or `#`.
[[nodiscard]] bool valid_name(std::string_view text) noexcept;
// A USB string descriptor: well-formed UTF-8, no controls, at most 126 UTF-16 units.
[[nodiscard]] bool valid_usb_string(std::string_view text) noexcept;
// "mim-" and the last part of the serial port's path: a board's serial.
[[nodiscard]] std::string mim_serial_of(std::string_view port);

// config.ini. Empty on success, else "line N: what is wrong"; out is unchanged
// on failure. Lines this version does not know are skipped and named in `ignored`.
[[nodiscard]] std::string parse_globals(std::string_view text, Config& out,
                                        std::string* ignored = nullptr);
[[nodiscard]] std::string format_globals(const Config& config);

// One file under device/.
[[nodiscard]] std::string parse_device(std::string_view text, DeviceConfig& out,
                                       std::string* ignored = nullptr);
[[nodiscard]] std::string format_device(const DeviceConfig& device);

// Two devices with one serial, name, port, adb port or switch key. Empty when all is well.
[[nodiscard]] std::string validate_config(const Config& config);

[[nodiscard]] uint16_t adb_port_of(const Config& config, size_t index) noexcept;
// Its name, or its serial when it has none.
[[nodiscard]] const std::string& label_of(const DeviceConfig& device) noexcept;
// The device a name or a serial means, or the count of devices when none.
[[nodiscard]] size_t find_device(const Config& config, std::string_view name_or_serial) noexcept;
// The first of ctrl+alt+1 .. ctrl+alt+9 no device uses, or empty.
[[nodiscard]] std::string free_switch_key(const Config& config);

} // namespace hids
