// SPDX-License-Identifier: MIT
//
// The daemon's icon in the system tray: the notification area on Windows, the
// menu bar on macOS, a StatusNotifierItem on Linux desktops that show them.
// Clicking it opens the window; its menu (where the desktop shows one) also
// stops the daemon.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hids {

struct TrayActions {
    std::function<void()> open;
    std::function<void()> quit;
};

// Shows the icon and runs its events on the calling thread (on macOS the main
// thread) until stop_tray(). Returns at once, with the reason in `why`, when
// there is no tray to show it in.
bool run_tray(const TrayActions& actions, std::string& why);
// Removes the icon and makes run_tray() return. Any thread may call it.
void stop_tray();

// The icon, `size` pixels square, as 0xAARRGGBB, rows from the top.
[[nodiscard]] std::vector<uint32_t> tray_icon_pixels(int size);

} // namespace hids
