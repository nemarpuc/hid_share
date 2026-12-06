// SPDX-License-Identifier: MIT
#pragma once

#include <string>

namespace hids {

// Where the settings, the daemon's own state and the control socket live
// (docs/CONFIG.md). The directories are created on first use.
//
// settings_dir() is the "settings" folder next to the program, or a folder of
// the user's own when that cannot be written to; HID_SHARE_SETTINGS_DIR
// names another. It holds config.ini, state.ini, daemon.log and device/.
[[nodiscard]] std::string settings_dir();
[[nodiscard]] std::string config_file_path();
[[nodiscard]] std::string state_file_path();
// A Unix socket path, or a named pipe name on Windows. Empty when no place
// private to this user could be found for it.
[[nodiscard]] std::string control_endpoint();

// This program's own absolute path.
[[nodiscard]] std::string executable_path();
#if defined(_WIN32)
// The user's SID as text (S-1-5-21-...); the same for an elevated process.
[[nodiscard]] std::string user_sid();
#endif
// True when this process runs with administrator rights it was elevated to
// (Windows); always false elsewhere.
[[nodiscard]] bool running_elevated();
// Why the settings folder must not be written by an elevated process, or empty:
// a folder the user can write may have been turned into a link to a system
// folder (a junction), and the daemon would then write there.
[[nodiscard]] std::string unsafe_settings_reason();

[[nodiscard]] bool read_file(const std::string& path, std::string& out);
// Writes through a temporary file so a crash never leaves half a file.
[[nodiscard]] bool write_file(const std::string& path, const std::string& text);

// The value of `key = value` in an ini-style text, or empty.
[[nodiscard]] std::string state_get(const std::string& text, const std::string& key);
// The text with that key set (or removed, for an empty value).
[[nodiscard]] std::string state_set(const std::string& text, const std::string& key,
                                    const std::string& value);

} // namespace hids
