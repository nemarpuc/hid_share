# Changelog

## 0.8.6 - 2026-12-30

- Windows: two-finger touchpad scrolling could scroll the window on this computer instead of the device.
- Windows: the input hooks were reinstalled again and again while the mouse moved, with a gap each time in which input reached this computer. They are now reinstalled only when one is gone, and without a gap.
- Windows: a cursor moved by something else while a device had the input made the device's pointer drift on every move after.
- Windows: the daemon runs at high priority and opts out of power throttling.
- Touchpad scrolling starts after half a notch instead of a whole one, and turning around is no longer delayed.

## 0.8.5 - 2026-12-10

- Linux: the cursor on the device froze for about 0.2 s every 2 seconds. The keyboard and mouse backend reopened every event node (24 here, 4-12 ms each) on the thread that forwards the mouse. A node found to be neither a mouse nor a keyboard is now left alone until it goes away.

## 0.8.4 - 2026-12-07

- Windows: with display scaling above 100 % the mouse on the device drifted to the right and down on every move: the daemon now uses real pixels (per-monitor DPI aware), as the mouse hook does.
- Windows: after switching with the window's button, the first click on the device could stay held there (its release went to the computer). A release Windows had queued before the switch no longer marks the next one as the computer's.
- Windows tray icon: a left click opened the window twice, and the right-click menu came back once closed. Clicking it while the window is open brings that window to the front.
- Windows: a request made while another was being served could find no free pipe and report that the daemon was not running (the window then showed it stopped for a moment). The client now waits for a free pipe.
- Windows: clicks and the wheel that mouse software injects (button remapping) reach the device instead of being dropped; injected moves are still ignored.
- Tests that run on a real Windows desktop in CI: the tray's clicks, the keyboard and mouse backend through SendInput, and the control pipe under load; CI also starts the real daemon on every system and times its answers.
- The window: a quick click (a touchpad tap) took effect up to half a second late; the frames after any input are now drawn at once.

## 0.8.3 - 2026-12-07

- Windows: every request to the daemon took 2 seconds, so the window froze and commands such as **Add** or a switch seemed not to work. The pipe has no half-close: the client waited for the end of the answer while the daemon waited for the client to close. An answer now ends with a NUL byte (on every system).
- The daemon answers each request on a thread of its own, so `status` is never held up by a slow command (a rescan); the window talks to the daemon on a thread of its own and never waits for it.
- A tray icon: the notification area on Windows, the menu bar on macOS, a StatusNotifierItem on Linux (needs libsystemd at build time). Clicking it opens the window (one per user; opening it again shows the open one); its menu stops the daemon.
- New **Connect known devices automatically** (`[daemon] auto_connect`, command `autoconnect on|off`), on by default: known devices are opened as soon as they are found, also right after login. Off, only **Look for devices** opens them.
- Windows: a board's COM port that is not plugged in is no longer opened on every scan (each try waited for the handshake timeout).
- The window: the device list lines up in a table, the refresh icon that sat on the heading's line is a **Look for devices** button, and settings are labelled rows with their switch at the right edge.

## 0.8.2 - 2026-12-06

- **Breaking:** no screen edges any more. The input moves only by a device's shortcut or its button in the window. Gone with them: placement, screen size, calibration, motion and acceleration settings, touch, the `x11`, `portal` and `layer_shell` backends (and with them Wayland, XCB, D-Bus and libei), clone mode and most of the window.
- One keyboard backend per system, chosen for games: `evdev` on Linux (the `input` group), Raw Input plus low-level hooks on Windows, an event tap on macOS. Shortcuts are seen whatever window has the focus.
- Zero setup: a device file needs only what differs from the defaults (a board announces `hid_share`, 1209:0001, at the fastest baud). **Add** gives a new device the next free `ctrl+alt+N`. **Set** records a shortcut by pressing it; mouse buttons 4 to 8 can be one.
- The daemon stays up: closing the window no longer stops it, a missing permission or USB error no longer ends it (it says what to do and tries again), a second start exits quietly. New **Start the daemon at login** (XDG autostart, a Task Scheduler task, a LaunchAgent).
- `hid_share_daemon` supervises itself: the worker is started again if it ends other than through `quit`, with the reason in `daemon.log`.
- Windows: the daemon asks for administrator rights when it starts, so games run as administrator are seen and blocked too. The window and `hid_share` stay unelevated; the control pipe is per user and open to them. **Start the daemon at login** is a Task Scheduler task with the highest rights (no prompt at logon, no time limit), created only when hid_share is under Program Files. The control pipe no longer stops serving after a failed `CreateNamedPipe`, and a client that never sends or reads is dropped after 2 seconds. As administrator the daemon does not run `adb` from the settings, calls `schtasks` by its full path, and refuses a settings folder that is a link.
- Windows: the Japanese mode keys (半角/全角, カタカナ/ひらがな, 英数) are sent as a tap on each press. Their releases do not reliably pair with their presses, which could leave 半角/全角 held on the device (seen as a long press).
- Volume, playback and brightness keys: on macOS they are captured at all now (they are system-defined events, read through NSEvent; before, they stayed on the Mac). On Windows they are recognised by their virtual key, so laptop Fn keys and keyboards whose driver sends them without a scan code (or injects them) reach the device. `hid_share.daemon` checks volume up end to end.
- Keys of an older file that this version does not use are skipped and named instead of refusing the file.
- New end-to-end test `hid_share.daemon` (simulated board and a stand-in keyboard backend).

## 0.8.1 - 2026-11-15

- **Breaking:** builds against libaoahid 0.2.1 and libmimusb 0.7.3 (libmimusb is the renamed libmimhid); libmimhid 0.2 is no longer supported. The CI and release pins name the new archives with their SHA-256. A board must run the libmimusb 0.7 firmware; the board list says when a board needs a flash.
- A clone is opened as an interfaces Spec with its own control rules, because libmimusb checks the descriptor of a HID Spec and real devices do not all pass that check.
- An IN endpoint of a board waits for room instead of dropping a report, so no movement is lost.
- Adding a board writes the values every board shares into its file (USB 2.0, 64-byte endpoint 0, LANGID 0x0409, HID 1.11, device release 1.00, 100 mA, the Linux HID limits, the waits); values already there are kept. Ids, strings and baud are still yours or a clone's. Loading a file still fills nothing in.
- New test `hid_share.board`, against libmimusb's simulated board (built only when libmimusb's sources and a TinyUSB checkout are given).
- Settings window: with no device it opens on a welcome with Start the daemon, Search and the boards and phones found; devices set up before are listed and editable while the daemon is off; a device's other tabs are under **Advanced**; a board file that lacks the usual values has a **Fill in the usual values** button.
- README is short; the details moved to `docs/USAGE.md`. New `CONTRIBUTING.md`, `SECURITY.md`, `CODE_OF_CONDUCT.md`, and issue and pull request templates.

## 0.8.0 - 2026-11-10

- Builds against libaoahid 0.2.0 and libmimhid 0.2.1. The CI and release pins name the new archives with their SHA-256. libaoahid 0.2.0 ships its own libusb, so the Linux and macOS packages now carry it beside the programs.
- **Breaking:** needs libmimhid 0.2.0, whose `*_init` functions no longer fill in values. A board's device file now has to give every value the board is opened with; nothing is assumed, and a board that lacks one is not opened (the status and the settings window name the missing keys). New required keys: `[mim]` `handshake_timeout_ms`, `link_timeout_ms`, `reconnect_timeout_ms`, `drain_timeout_ms`, `ready_timeout_ms` and the target's Linux HID parser limits `linux_descriptor_bytes`, `linux_fields_per_report`, `linux_global_stack_depth`, `linux_report_size_bits`, `linux_usages`, `linux_report_data_bits`; `[usb]` `bcd_usb`, `ep0_max_packet_size`, `language_id`, `vendor_id`, `product_id`, `manufacturer`, `product`, `bcd_device`, `max_power_ma`; and for each Node `poll_interval_ms`, `ep_in_size`, `ep_out_size`, `bcd_hid`, `country_code`. A clone brings its own ids, strings, power values and interface values, so those are not asked of it.
- The pid.codes test id 1209:0001 and the names "Generic" / "USB Input Device" are no longer assumed, and `status` has no `usb_test_id` line any more. Existing board files must be completed by hand.
- A Node or clone interface whose endpoint number is above the board's highest (new `max_endpoint_number` of libmimhid 0.2.0) is refused when opened, with the number named, instead of failing at the target's `SET_CONFIGURATION`. A clone whose interface has no poll interval, IN size or bcdHID is refused instead of being given `1 ms`, `64 B`, `0x0111`.

## 0.7.0 - 2026-11-07

- New command `rotate 0|90|180|270|next [DEVICE]` and a **Display was turned 90 degrees** button (Screen tab, Beta): when a device's display is turned, its tracked width and height swap and its touch rotation follows, so nothing has to be measured or typed again. The size in the files stays the one of the orientation it was measured in. Nothing tells the daemon how a display is held, so the turn is asked for by hand; it is forgotten when the device is opened again. `status` has a new `turn` line and `size` is the size as held now. Not run on a device.

## 0.6.2 - 2026-11-07

- Fixed `MIMHID_ERR_OVERFLOW` (`transport.maximum_report_bytes`) when opening a board whose reports are shorter than libmimhid's 1024 bytes, such as a full-speed RP2040 or RP2350 (64 bytes). The board is now asked for its own limit and opened again with it. Not run against a board.

## 0.6.1 - 2026-11-07

- New release archives: `linux-aarch64` and `windows-arm64`, the two platforms libaoahid and libmimhid already shipped. They are built and tested in CI; neither has been run on hardware.
- The Linux archives are built on Ubuntu 22.04 (glibc 2.35, like libaoahid and libmimhid). Before, they were built on Ubuntu 24.04 and needed glibc 2.38, so they did not start on Ubuntu 22.04 or 23.10 or on Debian 12. Ubuntu 22.04 has no libei package, so libei 1.5.0 is built from Debian's source tarball (pinned SHA-256, `.github/scripts/build-libei.sh`) and its `libei.so.1` is shipped in `bin/` next to the programs, with its licence under `licenses/libei/`.
- Fixed the release notes of 0.6.0 being empty: the release job looked for the heading `## 0.6.0` exactly and the dated heading did not match. A heading may carry ` - date` now, and a release with no changelog section fails instead of publishing empty notes.
- README: libaoahid 0.1 (not 4.0) for a phone.

## 0.6.0 - 2026-11-07

- A device's display name has no length limit any more (it was 48 bytes, which is 16 Japanese characters). It must be well-formed UTF-8 without controls, `=`, `;` or `#`. The GUI font has no CJK glyphs, so such a name shows as `?` in the window; the file, `status` and the CLI carry it intact. The board's USB strings (31 ASCII characters) are the board's limit and stay.
- The strings a board announces (`manufacturer`, `product`, `serial`, `configuration`, `interface_name`, and a clone's names) are UTF-8 of at most 126 characters, which is libmimhid's own limit (USB 2.0 9.6.7: a string descriptor holds 126 UTF-16 units; a character from U+10000 up counts twice). They were 31 ASCII characters, a limit of this program and not of the board. `hid_share` does not set `language_id` for you: it stays 0x0409 unless the file says otherwise.
- `lock` also works while the input is on the computer: no edge takes it to a device until the key is pressed again (`status`: `pc_locked`). New commands `hid_share lock` and `hid_share unlock` for backends that cannot see keys on the computer. A `switch` key or `enter` still takes the input and ends the lock. Not run on a real desktop yet.
- Shortcuts: a **Record keys** button beside each shortcut field takes the combination you press (Esc cancels); typing it still works.
- Builds against libmimhid 0.1.0 and libaoahid 0.1.0 (their version lines restarted; the old releases are gone). A board of another firmware version is told by `firmware_compatible`, since the protocol number no longer exists. `[mim] baud` takes any rate up to 2,147,483,647: the search can find 7,812,500 on an RP2040, which the old limit of 4,000,000 refused. The CI and release pins name the 0.1.0 assets with their SHA-256.

## 0.5.0

- Builds against libmimhid 2.0.0 and libaoahid 2.0.0 as re-released on 2026-10-29. Both Devices
  start from the libraries' initializers, which hold the same Linux HID limits as before, and each
  board Node from `mimhid_node_config_init(&config, interface)`. A Node whose close fails is now
  dropped, since both libraries consume it with every result but a refused argument (and
  `AOAHID_CLOSE_PENDING`). The release and CI pins move to the new assets. Not run against a
  board or a phone.

## 0.4.2

- Builds against libaoahid 2.0.0 and aoahid_adb_proxy 4.0.0, which take every wait as an
  argument of the call that waits. The phone link passes the same values as before (500 ms for
  a control request and for a report, 1000 ms for the close drain). The release and CI pins
  move to libaoahid 2.0.0. Not run against a phone.

## 0.4.1

- Builds against libmimhid 1.3.6. Its calls take their timeouts as arguments, so the serial
  link passes the same values as before (500 ms for each answer and report, 3000 ms for the
  re-attach, 1000 ms for the close drain); the device config's maximum report size is the
  library's limit (1024). The release and CI pins move to 1.3.6. Not yet run on a board.

## 0.4.0

- Closing the settings window stops a daemon that the window started. A daemon started elsewhere keeps running, and `hid_share quit` still stops any daemon.

- Boards run libmimhid 1.3.3 (protocol 6). A clone keeps the device's endpoint sizes (1 to
  the board's chip's packet size, 64 at full speed and 1024 at high speed) and the board
  answers a Feature report up to its `max_feature_bytes` (1024), so the Apex's 644-byte
  report is answered; a larger one is declared and left silent. Needs the 1.3.3 firmware on the board.

- Clone mode (a board only): the Connection tab can present a USB device plugged into this
  computer (a keyboard, a mouse) as the board's own. Its ids, strings, power values and every
  HID interface (number, polling interval, endpoint sizes, boot protocol, `bcdHID`, report
  descriptor with its Report IDs) are read from sysfs as they are and kept in `[clone]` of the
  device file. The mouse, keyboard and media switches cut the parts that are off out of the
  descriptors the other computer sees, and the input goes into the device's own reports
  (a 6-key array or an NKRO bitmap, the Consumer and mouse collections, a battery level when
  the device has one). Only the looks are copied: vendor interfaces are presented but silent,
  a Feature report above the board's `max_feature_bytes` is declared but cannot be answered,
  an endpoint size is kept as it is and cut to the board's chip's packet size, and touch mode
  is not available. The status gains `clone` and `clone_notes`.
- Touch mode is a beta: `[daemon] beta = true` shows a Beta tab (touch mode, the real size,
  rotation, tap and swipe settings, the descriptor values) in the settings window and
  takes them off the other tabs. The setting only hides the tab; a device with touch on
  keeps it. The wizard no longer asks for the real size (type it in the Beta tab).
- The settings window's tabs have plainer names: Connection, Measure, Layout, Inputs,
  Shortcuts, Pointer.
- The Measure tab says when the screen was probably turned after it was measured (the real
  size fits the travel only when swapped) and offers to swap the travel.
- The calibration wizard measures each edge by single steps: press 100, 10 and 1 toward
  the far edge without passing it; the press of 1 that moved nothing is not counted, so
  the count before it is exact to one count (`ProbeAxis`). There is no undo: a press
  that passed the edge means measuring again. The same in the settings window and in `hid_share calibrate`,
  for every link.
- A board's `[usb]` values have ordinary defaults: the pid.codes test id 1209:0001
  (for in-house testing only), `Generic` and `USB Input Device`. The two ids go together;
  one given alone is not completed and the board is not opened. The device status shows
  `usb_test_id`. `language_id` is new.
- A board's Nodes have their own USB interface values: `[usb.mouse]`, `[usb.keyboard]`,
  `[usb.media]`, `[usb.touch]` (interface number, name, polling interval, endpoint sizes,
  HID release, country code, Report ID). The numbers are checked against
  the board's limits; a change makes the board re-attach once. Nodes with the same
  `interface_number` share one HID interface and then each needs its own `report_id`.
- `[touch_hid]` sets the touchscreen's descriptor values (contacts, contact id and count,
  coordinate width, pressure, width, height, azimuth, scan time) for a board and a phone.
  Left out, the descriptors are what they were.

- The real size of the other screen is typed (`[detected] real_width`, `real_height`).
  With it and the travel the wizard measured in counts (`width`, `height`, kept as they
  were), the gain is calculated: the pixels across both edges over the counts across
  both, so it no longer has to be typed or taken as 1. The wizard's last step has the
  rows, shows the gain and warns when the two axes disagree by more than 1%; a typed
  `gain` still wins, and the Screen tab offers to drop it when it differs from the
  calculated one. With the real size given, the daemon works in real pixels.
- The touchscreen is built from the real size (turned by `rotation`), no longer from the
  measured counts, so a tap lands on the pixel the cursor is on and measuring again no
  longer re-attaches the board. Touch needs `real_width`, `real_height` and `rotation`;
  a file that has touch on without the real size reports them as missing. A **Test tap**
  button (`probe DEVICE tap X Y`) taps a quarter in from the top left corner to check the
  rotation.
- The wizard no longer says to push past the edge: every count pressed is counted, so the
  extra made the screen look bigger than it is.
- The HID tab holds every touch setting of the device, each following the computer unless
  set, the swipe settings included (they were hidden while the wheel swipe was off).
- The device page has fewer tabs: Setup (only while something is left to set, or while it
  is the open tab), Device (a board's USB values are under it), Screen, Placement, HID,
  Keys, Motion, Tools and Status (with the Reports). Long explanations are folded.

- Rotation is gone from the mouse: the wizard measures the screen as it is shown, so
  the screen's rotation is no longer asked for or needed, and `turn_input` is read and
  dropped. Only touch mode keeps `rotation`, with a note and a **Turn touch 90 degrees**
  button in the HID tab, because touch positions do not follow the screen's rotation.
- Rotation is gone from the mouse: the wizard measures the screen as it is shown, so
  the screen's rotation is no longer asked for or needed, and `turn_input` is read and
  dropped. Only touch mode keeps `rotation`, with a note and a **Turn touch 90 degrees**
  button in the HID tab, because touch positions do not follow the screen's rotation.
- Renamed from aoahid_share to hid_share: the include directory, namespace,
  programs, environment variables and repository.
- A MIM board (libmimhid) is now the main way to reach a target machine, of any
  kind; an Android phone over AOA (libaoahid) still works. A device's file says
  `link = aoa|mim`; a file without it is not opened and its status asks for the
  line (add `link = aoa` to files from earlier versions).
- Per board, new `[mim]` (`port`, `baud`) and `[usb]` sections. They have no defaults;
  boards differ in speed, so `baud` is each board's own, and adding a board from the
  search writes the fastest rate the search measured. The wait for a board's answer is
  a constant (500 ms), not a setting; an old `[mim] timeout_ms` line is read and dropped.
  See `docs/CONFIG.md`.
- One search: the refresh icon (`hid_share rescan`) looks for phones and boards. It
  asks every serial port whether a board answers; so does the daemon's first scan as
  it starts, and no other (not the ones after a failure, `reload` or `connect`). Ports in
  use are passed over. The separate Find buttons and `find_boards` are gone.
- A **Setup** tab, first for every device, lists what is left, in order, with the reason
  and the next action at each step: for a board, found, what the other computer sees,
  taken by the other computer, the other screen, where it sits; for a phone the same
  without the second. A device that is not fully set up opens on it when it is chosen in
  the list, and so does a device that was just added. One click copies a board's name and
  ids from a mouse plugged in here; one button saves what was edited and connects; the
  calibration wizard starts from the screen step, saves and applies, and the window moves on to the Placement tab. The Computer page
  lists what the last search found with a "Set it up" button for each, and says how to
  start while there is no device.
- Setup ends with **Try it**: it says which edge of which monitor to push the cursor
  through, has a row for the optional switch key (there is none unless it is set), and a
  button that sends the input to the device for five seconds and takes it back by itself
  (a backend that only crosses at the screen edge says so instead). Above the steps it
  shows when this computer's input could not be set up (the daemon's `capture_error`) or
  the desktop is still asking for permission, and under "Where it sits" the daemon's
  reason when the device is not placed.
- **The diagonal is gone, and Placement takes ratios.** `length` and `start` accept a percent
  of the edge the device sits on (`50%`, `25%`) as well as pixels; a ratio fits any monitor
  or device, and is what dragging or resizing a device in the picture now writes. Without a
  `length`, a device covers the whole edge. The physical size of the screen
  (`diagonal_inch`) and of a monitor (`monitor_diagonal_inch`) no longer size anything: old
  lines are read and dropped, the daemon no longer refuses a device for a monitor that
  reports no size, and the status key `density` is gone. The settings window and the
  wizard no longer ask for a diagonal, and `hid_share calibrate` no longer sets one.
- The Screen tab is reorganised: measure it (the wizard), what was measured, about the
  other screen (rotation, diagonal, pointer acceleration), and the rest under Advanced.
  It says what the width and height are: how far the cursor can travel, in mouse counts
  when measured (gain 1), not the real resolution.
- A board that was asked for but cannot be opened (it lacks what it cannot be opened
  without, or opening failed) now shows `[!]` in the list, as a phone does.
- **Fill from ADB is gone** (the `fill` command, the button, `detected.read_at`, the
  status keys `fill`, `reading` and `files_version`): reading a phone through adb did
  not work reliably. Screen size and gain are measured with the calibration wizard or
  typed. The ADB proxy stays; adb is run only to stop its server. A `read_at` line in
  an old file is read and dropped.
- The output side is split into a hub (queue, pacing, statistics) and one port
  per target; the AOA code is unchanged in behaviour.
- The settings window groups devices by link and has a USB tab for boards (the four
  values a board cannot be opened without, and the rest under Advanced).
- The USB tab of a board can copy everything a plugged-in mouse or touchscreen
  announces (ids, strings, serial number, release, current, power attributes;
  Linux). New `[usb]` keys: `bcd_device`, `max_power_ma`, `self_powered`,
  `remote_wakeup`, `configuration`.
- Builds need libmimhid 1.0 or newer as well as libaoahid; CI and release
  builds fetch libmimhid 1.0.1 and libaoahid 1.0.1.

## 0.3.11

- Interactive display calibration wizard in GUI and CLI (`hid_share calibrate`)
  to calibrate screen boundaries and cursor gain without ADB.
- Reorganized Screen tab in the settings window: simpler resolution and gain
  view, collapsed ADB details, and clear cursor idle / entry mode selection
  (parked, aligned, or corner).

## 0.3.10

- The daemon no longer exits or goes deaf when the desktop ends the capture
  (the compositor or X server restarts, or the portal session is closed). It
  keeps the devices open and starts a capture again every 15 seconds, as at
  startup; `status` says why meanwhile. See `docs/PLATFORMS.md`.

## 0.3.9

- Built against libaoahid 1.0.0 as re-released on 2026-10-11. This program's
  code is unchanged, but its options structures grew there (each profile can
  carry a battery report), so a 0.3.8 build cannot open its HIDs with the new
  library, nor this build with the old one: put the matching library next to
  the programs.

## 0.3.8

- Builds against libaoahid 1.0.0 as it is released. Only names changed: the
  media key call is `aoahid_toggle_usage` (it was `aoahid_toggle`), and the
  options fields are `contact_id`, `linux_hid_report_data_policy_bits`, and
  `linux_hid_report_size_policy_bits`. Behavior is the same.

## 0.3.7

- Builds against libaoahid 1.0.0: the `find_package` minimum is 1.0.0 and CI
  and the release build use the 1.0.0 release assets. libaoahid restarted its
  version numbering at 1.0.0 and withdrew the earlier release tags. The only
  code changes are the names of two calls, `aoahid_touchscreen_contact` (was
  `aoahid_touch`) and `aoahid_keyboard_key` (was `aoahid_kbd`), and a media key
  release that now names its key instead of 0.

## 0.3.6

- Volume up and volume down join the media keys: `volume_up` and
  `volume_down` in a device's `[keys]`, in `hid_share media`, and as
  buttons in the device's Tools tab.

## 0.3.5

- Shortcuts belong to each device. A device's file has a `[keys]` section:
  `switch` (to the device, and back to the computer when it has the input),
  `lock`, `resync` and the five media keys. All start empty.
- `lock` keeps the input on the device whatever edge the cursor reaches, for
  a game that takes the mouse. The same key, a `switch` key, `release`,
  `pause` or closing the device ends it. `status` has `locked` per device.
- A device's media keys go to that device, wherever the input is; several
  devices can each have their own.
- Gone: `toggle_hotkey`, `panic_hotkey`, `pause_hotkey`, `resync_hotkey`, the
  `[media]` hotkeys and `target` in `config.ini`, and `[device] hotkey`. They
  are still read, and dropped; set the keys again in each device's Keys tab.
  `hid_share pause`, `resume` and `release` are unchanged.
- `status`: `protocol` is 3; `media_target` is gone.
- Settings window: a Keys tab per device; the computer's page has an HID tab
  and no hotkeys; Tools, then Status and Reports, are the last tabs; Status
  lists what is wrong first; the media-key buttons are in each device's Tools.

## 0.3.4

- CI and release builds link libaoahid 4.2.0 (was 4.1.0). The `find_package`
  minimum (4.0.0) is unchanged.
- The vendored aoahid_adb_proxy is 3.2.1 (only its header's version macros
  differ from 3.2.0).

## 0.3.3

- `scroll_overlap` starts as `restart`: every wheel notch is a swipe of its own
  from the cursor. With `add` (the old start) the finger went further from the
  cursor with every notch, and the view drifted. The setting is labelled "Next
  notch during a swipe" and its help says what each value does.

## 0.3.2

- `[touch] swipe` turns the wheel swipe on and off; it is off by default and
  the settings window shows the swipe settings only while it is on. The swipe
  settings start from values to begin with: 100 device pixels per notch in both
  directions (a starting value, not measured against a mouse wheel), 4 steps
  in 8 ms, put down 1 ms before the first step, lifted 200 ms after the last, a
  notch during a swipe added to it.

## 0.3.0

- Touchscreen mode (`[touch]`, global and per device): registers a touchscreen
  next to the mouse and keyboard. The tap button (`tap_button`, left by
  default) becomes a tap at the tracked cursor position and moving while it is
  held drags. Needs the device's `width`, `height` and `rotation`; the
  position is converted for every rotation and mount (docs/MATH.md).
- The wheel can swipe a second finger (`scroll`, `scroll_pan` in device pixels
  per notch). Every notch is a swipe: put down where the cursor is, moved in
  `scroll_steps` steps (the first `scroll_start_ms` after the finger is down,
  the last `scroll_total_ms` after the first), and lifted `scroll_release_ms`
  after the last step. Android takes a swipe split in steps for a scroll more
  readily than a jump. A notch that comes while a swipe goes on is added to
  what is left of it, or lifts that finger and starts again
  (`scroll_overlap = add | restart`).
- Android drops a touch when a mouse report arrives while it is down, so no
  mouse movement is sent while a finger is down: it is summed and sent in one
  report after the finger's lift. While the tap button is held the cursor
  therefore stays where it was and jumps to the drop point (docs/CONFIG.md).
- The daemon scans for devices when it starts (stopping the adb server first,
  as for any scan that was asked for). A device that has a file and shows up
  in a scan is listed but no longer opened by itself; it is opened with
  `connect` or the Connect button. A device that was connected that way and
  drops out still comes back by itself.
- New `reports SERIAL|NAME` command and a Reports tab on a device's page: the
  calls handed to the device (mouse, keys, media keys, touch contacts), one
  line each, grouped by report. Recorded only while it is being watched.
- The migration of the 0.2 file layout was removed.

## 0.2.1

- The daemon stops a running adb server before every scan that was asked for (a
  reload, `rescan`, `connect`), so a phone the server had claimed is found
  again. It is switched off with `kill_server = false` under `[adb]`.

## 0.2.0

The settings window was rebuilt.

- Black on white, laid out like a device manager: the computer and the devices
  on the left, and under the list the buttons that connect or disconnect the
  one chosen (for the computer: disconnect all, stop the daemon). On the right
  every setting is a row with its name at the left and its control at the right
  edge: real switches for on and off, drop-downs, fields. A device has the tabs
  Device, Placement, Screen, Motion, Status and Tools; the computer has General,
  Motion (the polling rate is here), ADB, Status and Tools.
- Every key of the config files and every key of `hid_share status` is shown
  with its unit, default and meaning (as a tip on the name), and every setting
  can be edited except the serial number and the date a device was read, which
  mean nothing when typed. A value the parsers refuse stays on screen with their
  reason and holds Apply back.
- The devices are listed only while the daemon runs; before that the button at
  the bottom left starts it.
- A device that is open can be disconnected even when "In use" has been switched
  off.
- The polling rate (`report_rate_hz`) can be set for each device (its Motion
  tab, or `[motion]` in its file); a device without one follows the computer's.
- `x11`: while the input is on a device the PC's cursor is held where it was
  taken. It was hidden but kept moving over the screen (and its edges and hot
  corners) before.
- Removed background automatic USB device scanning; devices are scanned only
  when asked (`rescan`), with a refresh button placed at the top right of the
  device list.
- Rescan immediately detects and drops physically unplugged devices, and
  automatically connects and applies configuration for previously configured
  devices.
- The device list now displays only currently connected devices by default;
  disconnected configured devices are tucked away under a "Disconnected" group.
- Fix: "Fill from ADB" can now be used on unconfigured devices as long as their
  ADB proxy is running, without requiring the layout to already be ready.
