// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hids {

struct HidKey {
    uint16_t usage{};
    // True for a Consumer page usage (media key), false for the Keyboard page.
    bool media{};
};

// Linux input key code (linux/input-event-codes.h KEY_*) to its HID usage.
// The mapping is by physical key; Android's own layout turns it into
// characters. False for a key with no entry.
[[nodiscard]] bool evdev_to_hid(unsigned code, HidKey& out) noexcept;

// Linux BTN_LEFT..BTN_TASK to a one-based HID button. False for other codes.
[[nodiscard]] bool evdev_to_button(unsigned code, unsigned& button) noexcept;

// Modifier bits a Hotkey and the pressed state are compared with.
inline constexpr uint8_t mod_ctrl = 1;
inline constexpr uint8_t mod_shift = 2;
inline constexpr uint8_t mod_alt = 4;
inline constexpr uint8_t mod_meta = 8;

// The modifier bit of a Keyboard page usage 0xE0-0xE7, else 0.
[[nodiscard]] uint8_t modifier_bit(uint16_t usage) noexcept;

// A key combination: modifiers and one key, or one mouse button (usage
// hotkey_button + n, for button n). Buttons 1 to 3 are never a hotkey.
inline constexpr uint16_t hotkey_button = 0xF000;

struct Hotkey {
    uint8_t modifiers{};
    uint16_t usage{};
    [[nodiscard]] bool set() const noexcept { return usage != 0; }
    [[nodiscard]] bool operator==(const Hotkey&) const = default;
};

// Parses "ctrl+alt+s", "ctrl+mouse4" or "key_35" (any Keyboard page usage in hex).
// An empty string gives an unset Hotkey and succeeds. False for an unknown name or a
// combination without a non-modifier key.
[[nodiscard]] bool parse_hotkey(std::string_view text, Hotkey& out) noexcept;
// The text parse_hotkey() reads back; empty for an unset Hotkey.
[[nodiscard]] std::string format_hotkey(const Hotkey& hotkey);

} // namespace hids
