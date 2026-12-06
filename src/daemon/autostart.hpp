// SPDX-License-Identifier: MIT
#pragma once

#include <string>

namespace hids {

// Starting the daemon when the user logs in: an XDG autostart entry on Linux, a
// value under HKCU\...\Run on Windows, a LaunchAgent on macOS (which also starts
// it again if it ever ends).
[[nodiscard]] bool autostart_enabled();
// `daemon` is the daemon program's absolute path. Empty on success, else why not.
[[nodiscard]] std::string set_autostart(bool on, const std::string& daemon);

} // namespace hids
