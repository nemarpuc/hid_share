# Using hid_share

Three programs:

- `hid_share_daemon` does the work. It watches the keyboard for shortcuts, opens the devices that have a file whenever they are plugged in, and sends the input to the one that has it. It has no window, only a tray icon: clicking it opens `hid_share_gui`; its menu (Windows, macOS) also stops the daemon.
- `hid_share_gui` shows what the daemon sees and sends it commands. Closing it leaves the daemon running. Opening it again shows the window already open.
- `hid_share COMMAND` sends one command from a terminal.

Only one daemon runs per user; starting a second one does nothing. If it crashes it is started again ([PLATFORMS.md](PLATFORMS.md)). On Windows it asks for administrator rights when it starts.

## Adding a device

**A board (MIM):** flash the libmimusb firmware of the same minor version as the library, wire it to this computer's serial port and plug its USB side into the other machine. Press **Look for devices** (it searches every serial port once), then **Add**. The board announces itself as `hid_share` with the pid.codes test id 1209:0001; to change that, edit `[usb]` in its file ([CONFIG.md](CONFIG.md)) and press **Reload**.

**A phone (AOA):** install libaoahid's udev rule on Linux, or a WinUSB driver on Windows ([libaoahid PORTING.md](https://github.com/nemarpuc/libaoahid/blob/main/docs/PORTING.md)). Plug the phone in, press **Look for devices**, then **Add**.

A device that has a file is opened whenever it is plugged in, also right after login when the daemon starts at login. Its switch turns that off without forgetting it; **Forget** deletes its file. **Connect known devices automatically** off (`auto_connect = false`) opens devices only when **Look for devices** is pressed.

## Shortcuts

Each device has one: it takes the input to the device, and back when the device has it. Pressing another device's shortcut moves the input straight there.

- **Set** records one: press it after the button. Escape alone cancels. Mouse buttons 4 to 8 work too, alone or with modifiers; buttons 1 to 3 do not.
- Left and right Ctrl, Shift, Alt and Meta count as the same key.
- The shortcut is seen whatever window has the focus, a full-screen game included. While the computer has the input the shortcut also reaches the computer; pick a combination your games do not use.
- The input is taken only once every key is up, so nothing stays held on the computer. A key held when the input moves is released on the device.

If the device is unplugged, the input comes back by itself.

## adb keeps working (phones)

While the daemon holds a phone, `adb` cannot open it. Set `proxy = true` under `[adb]` in the phone's file and the daemon serves the phone's ADB interface on `127.0.0.1:6555` (the next phone `6556`, ...). Run `adb connect 127.0.0.1:6555` yourself. To free the interface, the daemon stops the adb server (`adb kill-server`) before it opens such a phone, and once more when it exits.

## Commands

`NAME` is a device's name or serial.

| | |
|---|---|
| `status` | what the daemon sees, one `key=value` per line |
| `switch NAME` | input to that device, or back when it has it |
| `pc` | input back to this computer |
| `learn NAME`, `learn cancel` | the next key combination becomes its shortcut |
| `key NAME COMBO` | set its shortcut (`ctrl+alt+1`, `shift+f5`, `mouse4`); `none` clears it |
| `enable NAME on\|off` | open it when plugged in, or leave it alone |
| `add SERIAL` | give a plugged-in device a file |
| `forget NAME` | delete a device's file |
| `rescan` | look for phones and search the serial ports for boards |
| `reload` | read the files again |
| `autostart on\|off` | start the daemon at login |
| `autoconnect on\|off` | open known devices as soon as they are found, or only on `rescan` |
| `quit` | stop the daemon |

The daemon's log is `daemon.log` in the settings folder, started over on every run; the window shows its end.

## What has been tested

- Unit tests: the files, shortcuts, and the edit that keeps a file's comments.
- `hid_share.board`: a board against libmimusb's simulated board (the firmware core run on this PC): it attaches with the ids from its file, and mouse, keyboard and media reports arrive.
- `hid_share.daemon`: the daemon end to end against the simulated board and a stand-in keyboard backend: a shortcut takes the input and gives it back, keys reach the board only while it has the input, the shortcut's own keys never do, a recorded shortcut is written to the file, the window's switch command works, volume up reaches the board and is released, and with `autoconnect off` a daemon started again leaves the board alone until `rescan`.
- `hid_share.platform`: the control endpoint answers at once, many requests together, a `status` while a slow command runs, and a long answer whole. On Windows (CI desktop) also: a tray click opens the window once and the menu shows once; Raw Input sees a shortcut; while the input is taken clicks and the wheel are the device's, a button held at the switch is released to the computer, the cursor stays parked and comes back after.
- The daemon on Linux without the `input` group: it keeps running, answers commands and names the fix. Killed with SIGSEGV or SIGABRT, it is started again within a second; `quit` and SIGTERM stop it for good; `autostart on|off` writes and removes the autostart entry. The tray icon shows in an Xfce panel, clicking it opens the window, it goes away with `quit` and SIGTERM, and stays through a worker restart.
- **Not tested:** the `evdev`, `windows` and `macos` keyboard backends with a real keyboard; the administrator prompt, the elevated pipe and the logon task on real Windows (built in CI only); a real board, phone or target machine; any game.
