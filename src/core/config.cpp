// SPDX-License-Identifier: MIT
#include "hid_share/config.hpp"

#include "hid_share/keymap.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>

namespace hids {
namespace {

std::string_view trim(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        text.remove_suffix(1);
    return text;
}

bool to_bool(const std::string_view text, bool& out) noexcept {
    if (text == "true" || text == "yes" || text == "on" || text == "1")
        out = true;
    else if (text == "false" || text == "no" || text == "off" || text == "0")
        out = false;
    else
        return false;
    return true;
}

bool to_uint(std::string_view text, const uint64_t low, const uint64_t high,
             uint64_t& out) noexcept {
    const bool hex = text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    if (hex)
        text.remove_prefix(2);
    uint64_t value = 0;
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), value, hex ? 16 : 10);
    if (text.empty() || error != std::errc() || end != text.data() + text.size() || value < low ||
        value > high)
        return false;
    out = value;
    return true;
}

template <typename T>
bool to_number(const std::string_view text, const uint64_t low, const uint64_t high, T& out) {
    uint64_t value = 0;
    if (!to_uint(text, low, high, value))
        return false;
    out = static_cast<T>(value);
    return true;
}

// 5555-5585 is the range adb scans for emulators.
bool to_adb_port(const std::string_view text, uint16_t& out, const bool zero_ok) noexcept {
    uint16_t port = 0;
    if (zero_ok && text == "0") {
        out = 0;
        return true;
    }
    if (!to_number(text, 1024, 65535, port) || (port >= 5555 && port <= 5585))
        return false;
    out = port;
    return true;
}

bool name_character(const char c) noexcept {
    return static_cast<unsigned char>(c) >= 0x20 && c != 0x7F && c != '=' && c != ';' && c != '#';
}

// RFC 3629, without controls (C1) or the line and paragraph separators.
bool well_formed_utf8(const std::string_view text) noexcept {
    size_t i = 0;
    while (i < text.size()) {
        const auto b0 = static_cast<unsigned char>(text[i]);
        if (b0 < 0x80) {
            ++i;
            continue;
        }
        size_t extra = 0;
        uint32_t code = 0;
        uint32_t least = 0;
        if (b0 >= 0xC2 && b0 <= 0xDF) {
            extra = 1;
            code = b0 & 0x1FU;
            least = 0x80;
        } else if (b0 >= 0xE0 && b0 <= 0xEF) {
            extra = 2;
            code = b0 & 0x0FU;
            least = 0x800;
        } else if (b0 >= 0xF0 && b0 <= 0xF4) {
            extra = 3;
            code = b0 & 0x07U;
            least = 0x10000;
        } else {
            return false;
        }
        if (i + extra >= text.size())
            return false;
        for (size_t k = 1; k <= extra; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0U) != 0x80U)
                return false;
            code = (code << 6) | (next & 0x3FU);
        }
        if (code < least || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
            return false;
        if ((code >= 0x80 && code <= 0x9F) || code == 0x2028 || code == 0x2029)
            return false;
        i += extra + 1;
    }
    return true;
}

char upper(const char c) noexcept {
    return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
}

bool same_ignoring_case(const std::string_view a, const std::string_view b) noexcept {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(),
                      [](const char x, const char y) { return upper(x) == upper(y); });
}

bool plain_text(const std::string_view value) noexcept {
    for (const char c : value) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F || c == ';' || c == '#')
            return false;
    }
    return true;
}

bool to_usb_text(const std::string_view value, std::string& out) {
    if (!valid_usb_string(value) || !plain_text(value))
        return false;
    out = value;
    return true;
}

bool to_link(const std::string_view value, LinkKind& out) noexcept {
    if (value == "aoa")
        out = LinkKind::aoa;
    else if (value == "mim")
        out = LinkKind::mim;
    else if (value.empty())
        out = LinkKind::unset;
    else
        return false;
    return true;
}

const char* link_name(const LinkKind link) noexcept {
    return link == LinkKind::aoa ? "aoa" : link == LinkKind::mim ? "mim" : "";
}

std::string hex4(const uint16_t value) {
    char text[8];
    std::snprintf(text, sizeof text, "0x%04X", value);
    return text;
}

std::string line_error(const size_t line, const std::string& what) {
    return "line " + std::to_string(line) + ": " + what;
}

// The result of one line: taken, unknown (skipped and reported), or a bad value.
enum class Take { ok, unknown, bad };

// Walks an ini text. on_value(section, key, value) says what became of each line.
template <typename OnValue>
std::string read_ini(std::string_view text, std::string* ignored, OnValue&& on_value) {
    size_t line_number = 0;
    std::string section;
    if (text.substr(0, 3) == "\xEF\xBB\xBF")
        text.remove_prefix(3);
    while (!text.empty()) {
        const size_t newline = text.find('\n');
        std::string_view line = text.substr(0, newline);
        text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
        ++line_number;
        // A comment starts at ';' or '#' at the start of a line or after white space.
        for (size_t i = 0; i < line.size(); ++i) {
            if ((line[i] == ';' || line[i] == '#') &&
                (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t')) {
                line = line.substr(0, i);
                break;
            }
        }
        line = trim(line);
        if (line.empty())
            continue;
        if (line.front() == '[') {
            if (line.back() != ']')
                return line_error(line_number, "the section name is not closed");
            section = trim(line.substr(1, line.size() - 2));
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos)
            return line_error(line_number, "expected key = value");
        const std::string_view key = trim(line.substr(0, equals));
        const std::string_view value = trim(line.substr(equals + 1));
        switch (on_value(std::string_view(section), key, value)) {
        case Take::ok:
            break;
        case Take::unknown:
            if (ignored != nullptr)
                *ignored += (ignored->empty() ? "" : ", ") + std::string("[") + section + "] " +
                            std::string(key);
            break;
        case Take::bad:
            return line_error(line_number,
                              "invalid value: " + std::string(key) + " = " + std::string(value));
        }
    }
    return {};
}

Take taken(const bool ok) noexcept { return ok ? Take::ok : Take::bad; }

struct Writer {
    std::string text;
    void section(const char* name) {
        if (!text.empty())
            text += '\n';
        text += '[';
        text += name;
        text += "]\n";
    }
    void put(const std::string_view key, const std::string_view value) {
        text += key;
        text += " = ";
        text += value;
        text += '\n';
    }
};

const char* yes_no(const bool value) noexcept { return value ? "true" : "false"; }

} // namespace

bool valid_serial(const std::string_view text) noexcept {
    if (text.empty() || text.size() > 64 || text.front() == '.')
        return false;
    for (const char c : text) {
        const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                           (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.';
        if (!plain)
            return false;
    }
    static constexpr std::string_view kept[] = {
        "CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
        "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    const std::string_view stem = text.substr(0, text.find('.'));
    return std::none_of(std::begin(kept), std::end(kept), [&](const std::string_view name) {
        return same_ignoring_case(stem, name);
    });
}

std::string mim_serial_of(const std::string_view port) {
    if (port.empty())
        return {};
    const size_t cut = port.find_last_of("/\\");
    std::string name(cut == std::string_view::npos ? port : port.substr(cut + 1));
    for (char& each : name) {
        const bool plain = (each >= '0' && each <= '9') || (each >= 'A' && each <= 'Z') ||
                           (each >= 'a' && each <= 'z') || each == '-' || each == '_' ||
                           each == '.';
        if (!plain)
            each = '_';
    }
    if (name.size() > 60)
        name.resize(60);
    return "mim-" + name;
}

bool valid_name(const std::string_view text) noexcept {
    if (!std::all_of(text.begin(), text.end(), name_character) || !well_formed_utf8(text))
        return false;
    return text.empty() || (text.front() != ' ' && text.back() != ' ');
}

bool valid_usb_string(const std::string_view text) noexcept {
    for (const char c : text) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F)
            return false;
    }
    if (!well_formed_utf8(text))
        return false;
    size_t units = 0;
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if ((byte & 0xC0U) != 0x80U)
            units += byte >= 0xF0U ? 2 : 1;
    }
    return units <= 126;
}

std::string parse_globals(const std::string_view text, Config& out, std::string* ignored) {
    Config config = out;
    const std::string error =
        read_ini(text, ignored,
                 [&](const std::string_view section, const std::string_view key,
                     const std::string_view value) {
                     if (section == "daemon") {
                         if (key == "auto_connect")
                             return taken(to_bool(value, config.auto_connect));
                         return Take::unknown;
                     }
                     if (section != "adb")
                         return Take::unknown;
                     if (key == "kill_server")
                         return taken(to_bool(value, config.adb_kill_server));
                     if (key == "path") {
                         config.adb_path = value;
                         return taken(plain_text(value));
                     }
                     if (key == "first_port")
                         return taken(to_adb_port(value, config.adb_first_port, false));
                     return Take::unknown;
                 });
    if (!error.empty())
        return error;
    out = std::move(config);
    return {};
}

std::string format_globals(const Config& c) {
    Writer out;
    out.section("daemon");
    out.put("auto_connect", yes_no(c.auto_connect));
    out.section("adb");
    out.put("kill_server", yes_no(c.adb_kill_server));
    out.put("path", c.adb_path);
    out.put("first_port", std::to_string(c.adb_first_port));
    return out.text;
}

std::string parse_device(const std::string_view text, DeviceConfig& out, std::string* ignored) {
    DeviceConfig d;
    const std::string error =
        read_ini(text, ignored,
                 [&](const std::string_view section, const std::string_view key,
                     const std::string_view value) {
                     if (section == "device") {
                         if (key == "serial") {
                             d.serial = value;
                             return taken(value.empty() || valid_serial(value));
                         }
                         if (key == "name") {
                             d.name = value;
                             return taken(valid_name(value));
                         }
                         if (key == "enabled")
                             return taken(to_bool(value, d.enabled));
                         if (key == "link")
                             return taken(to_link(value, d.link));
                         if (key == "switch_key") {
                             Hotkey hotkey;
                             d.switch_key = value;
                             return taken(parse_hotkey(value, hotkey));
                         }
                     } else if (section == "mim") {
                         if (key == "port") {
                             d.mim.port = value;
                             return taken(value.size() <= 255 && plain_text(value));
                         }
                         if (key == "baud") {
                             if (value == "fastest" || value.empty()) {
                                 d.mim.baud = baud_fastest;
                                 return Take::ok;
                             }
                             return taken(to_number(value, 1200, 0xFFFFFFFE, d.mim.baud));
                         }
                     } else if (section == "usb") {
                         if (key == "vendor_id")
                             return taken(to_number(value, 1, 0xFFFF, d.mim.vendor_id));
                         if (key == "product_id")
                             return taken(to_number(value, 1, 0xFFFF, d.mim.product_id));
                         if (key == "manufacturer")
                             return taken(to_usb_text(value, d.mim.manufacturer));
                         if (key == "product")
                             return taken(to_usb_text(value, d.mim.product));
                         if (key == "serial")
                             return taken(to_usb_text(value, d.mim.serial));
                     } else if (section == "adb") {
                         if (key == "proxy")
                             return taken(to_bool(value, d.adb_proxy));
                         if (key == "port")
                             return taken(to_adb_port(value, d.adb_port, true));
                     }
                     return Take::unknown;
                 });
    if (!error.empty())
        return error;
    if (d.link == LinkKind::mim && d.adb_proxy)
        return "a board has no ADB interface: set [adb] proxy = false";
    out = std::move(d);
    return {};
}

std::string format_device(const DeviceConfig& d) {
    Writer out;
    out.section("device");
    out.put("serial", d.serial);
    out.put("name", d.name);
    out.put("enabled", yes_no(d.enabled));
    out.put("link", link_name(d.link));
    out.put("switch_key", d.switch_key);
    if (d.link == LinkKind::mim) {
        out.section("mim");
        out.put("port", d.mim.port);
        out.put("baud", d.mim.baud == baud_fastest ? "fastest" : std::to_string(d.mim.baud));
        out.section("usb");
        out.put("vendor_id", hex4(d.mim.vendor_id));
        out.put("product_id", hex4(d.mim.product_id));
        out.put("manufacturer", d.mim.manufacturer);
        out.put("product", d.mim.product);
        out.put("serial", d.mim.serial);
    } else {
        out.section("adb");
        out.put("proxy", yes_no(d.adb_proxy));
        out.put("port", std::to_string(d.adb_port));
    }
    return out.text;
}

uint16_t adb_port_of(const Config& config, const size_t index) noexcept {
    if (index >= config.devices.size())
        return 0;
    if (config.devices[index].adb_port != 0)
        return config.devices[index].adb_port;
    // The devices without a port of their own take the free ones upward from
    // first_port, in their order.
    const auto taken_port = [&](const unsigned port) {
        if (port >= 5555 && port <= 5585)
            return true;
        return std::any_of(config.devices.begin(), config.devices.end(),
                           [&](const DeviceConfig& device) { return device.adb_port == port; });
    };
    unsigned port = config.adb_first_port;
    for (size_t before = 0; before <= index; ++before) {
        if (config.devices[before].adb_port != 0)
            continue;
        while (port < 65535 && taken_port(port))
            ++port;
        if (before == index)
            break;
        ++port;
    }
    return static_cast<uint16_t>(std::min(port, 65535U));
}

const std::string& label_of(const DeviceConfig& device) noexcept {
    return device.name.empty() ? device.serial : device.name;
}

size_t find_device(const Config& config, const std::string_view name_or_serial) noexcept {
    if (name_or_serial.empty())
        return config.devices.size();
    for (size_t index = 0; index < config.devices.size(); ++index) {
        if (config.devices[index].serial == name_or_serial)
            return index;
    }
    for (size_t index = 0; index < config.devices.size(); ++index) {
        if (config.devices[index].name == name_or_serial)
            return index;
    }
    return config.devices.size();
}

std::string free_switch_key(const Config& config) {
    for (char digit = '1'; digit <= '9'; ++digit) {
        const std::string candidate = std::string("ctrl+alt+") + digit;
        Hotkey wanted;
        static_cast<void>(parse_hotkey(candidate, wanted));
        const bool used = std::any_of(
            config.devices.begin(), config.devices.end(), [&](const DeviceConfig& device) {
                Hotkey other;
                return parse_hotkey(device.switch_key, other) && other.set() &&
                       other.usage == wanted.usage && other.modifiers == wanted.modifiers;
            });
        if (!used)
            return candidate;
    }
    return {};
}

std::string validate_config(const Config& config) {
    const std::vector<DeviceConfig>& devices = config.devices;
    if (devices.size() > max_devices)
        return "there are more than " + std::to_string(max_devices) + " devices";
    for (size_t a = 0; a < devices.size(); ++a) {
        const DeviceConfig& one = devices[a];
        if (one.link == LinkKind::mim && !one.mim.port.empty() &&
            one.serial != mim_serial_of(one.mim.port))
            return label_of(one) + " is on " + one.mim.port + ", so its serial is " +
                   mim_serial_of(one.mim.port);
        Hotkey key_a;
        static_cast<void>(parse_hotkey(one.switch_key, key_a));
        for (size_t b = a + 1; b < devices.size(); ++b) {
            const DeviceConfig& two = devices[b];
            if (!one.serial.empty() && same_ignoring_case(one.serial, two.serial))
                return "two devices have the serial " + one.serial;
            if (label_of(one) == label_of(two))
                return "two devices are called " + label_of(one);
            if ((!one.name.empty() && one.name == two.serial) ||
                (!two.name.empty() && two.name == one.serial))
                return "a device is named after another device's serial";
            if (one.link == LinkKind::aoa && two.link == LinkKind::aoa && one.adb_proxy &&
                two.adb_proxy && adb_port_of(config, a) == adb_port_of(config, b))
                return label_of(one) + " and " + label_of(two) + " use the same adb port";
            if (one.link == LinkKind::mim && two.link == LinkKind::mim && !one.mim.port.empty() &&
                one.mim.port == two.mim.port)
                return label_of(one) + " and " + label_of(two) + " use the port " + one.mim.port;
            Hotkey key_b;
            static_cast<void>(parse_hotkey(two.switch_key, key_b));
            if (key_a.set() && key_b.set() && key_a.usage == key_b.usage &&
                key_a.modifiers == key_b.modifiers)
                return label_of(one) + " and " + label_of(two) + " have the same switch key";
        }
    }
    return {};
}

} // namespace hids
