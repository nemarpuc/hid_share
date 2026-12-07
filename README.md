# hid_share

One keyboard and mouse for several machines. Press a device's shortcut (or its button in the window) and the input goes to it; press it again and it comes back.

Each device is reached one of two ways:

- **A board (MIM):** a Raspberry Pi Pico or Pico 2 running [libmimusb](https://github.com/nemarpuc/libmimusb) firmware, between this computer (serial) and the other one (USB keyboard and mouse). Works with anything that takes a USB keyboard and mouse.
- **A phone (AOA):** an Android phone on its own USB cable, through [libaoahid](https://github.com/nemarpuc/libaoahid) (Android Open Accessory 2.0 HID). No extra hardware.

Linux, Windows and macOS.

> **Status:** tested with libmimusb's simulated board and a stand-in keyboard backend. Not yet run with a real board, phone or keyboard since 0.8.2; On Windows the tray, the keyboard and mouse backend (with simulated input) and the daemon run on a CI desktop; macOS is built and started in CI. Details: [docs/USAGE.md](docs/USAGE.md#what-has-been-tested).

## Install

Download an archive from Releases (`linux-x86_64`, `linux-aarch64`, `macos-arm64`, `macos-x86_64`, `windows-x86_64`, `windows-arm64`, with `SHA256SUMS`). Linux needs glibc 2.35 or newer and `libusb-1.0`.

Or build:

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH="/path/to/libaoahid;/path/to/libmimusb"
cmake --build build
ctest --test-dir build
```

## Use

1. Give the permission your system needs once ([docs/PLATFORMS.md](docs/PLATFORMS.md)). On Linux: `sudo usermod -aG input $USER`, then log out and in.
2. Run `hid_share_gui`. It starts the daemon (on Windows, allow the administrator prompt), which keeps running after the window is closed, sits in the tray (bottom right on Windows, the menu bar on macOS) and is started again if it crashes. Click its tray icon to open the window again. Switch on **Start the daemon at login** to have it always there; known devices are then connected right after login (**Connect known devices automatically**).
3. Plug a phone or board in, press **Look for devices**, then **Add**. It gets the shortcut `ctrl+alt+1` (the next one `ctrl+alt+2`, ...).
4. Press the shortcut. **Set** records a different one: press it after the button, a key combination or a side mouse button.

Everything else (USB ids and names a board announces, serial port, ADB proxy) is in the device's file: [docs/CONFIG.md](docs/CONFIG.md).

## Documents

| | |
|---|---|
| [docs/USAGE.md](docs/USAGE.md) | Phones, boards, shortcuts, ADB proxy, commands, what has been tested |
| [docs/CONFIG.md](docs/CONFIG.md) | The files and every key |
| [docs/PLATFORMS.md](docs/PLATFORMS.md) | Permissions and limits on each system |

## License

MIT. Vendored: [aoahid_adb_proxy](third_party/licenses/aoahid_adb_proxy-LICENSE.txt) (MIT), [doctest](tests/third_party/doctest.h) (MIT).
