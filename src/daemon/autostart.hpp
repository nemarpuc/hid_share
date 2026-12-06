// SPDX-License-Identifier: MIT
#pragma once

#include <string>

namespace hids {

// Starting this program (the daemon) when the user logs in: an XDG autostart
// entry on Linux, a LaunchAgent on macOS, and on Windows a Task Scheduler task
// that runs it with the highest rights at logon (docs/PLATFORMS.md).
[[nodiscard]] bool autostart_enabled();
// Empty on success, else why not.
[[nodiscard]] std::string set_autostart(bool on);

} // namespace hids
