# Platforms

`hid_share_daemon` is a small supervisor that runs the daemon (`--worker`) and starts it again a second later if it ends any other way than `quit` (a crash included); the reason is written to `daemon.log`. When a process ends the system gives the keyboard and mouse back, so a crash never leaves them taken. The supervisor also shows the tray icon, so it stays through a restart.

Each system has one keyboard backend. It sees every key whatever window has the focus, so shortcuts work in full-screen games. Until the permission below is given the daemon keeps running, says what is missing, and tries again every 3 seconds.

## Linux

- Reads `/dev/input/event*` directly, so it is the same under X11, any Wayland compositor and the console. It needs the `input` group: `sudo usermod -aG input $USER`, then log out and in.
- While a device has the input, every keyboard and mouse is taken from the system with `EVIOCGRAB`. A device another program has taken already (a key remapper) is left to it.
- Boards: the serial port needs the `uucp` group (Arch) or `dialout` (Debian, Ubuntu).
- Phones: libaoahid's udev rule.
- The tray icon is a [StatusNotifierItem](https://specifications.freedesktop.org/status-notifier-item-spec/latest/) over D-Bus (sd-bus, from libsystemd). KDE, Xfce, LXQt and most other panels show it; GNOME needs the AppIndicator extension. Without a tray the daemon runs the same, without an icon.
- **Start the daemon at login** writes `~/.config/autostart/hid_share_daemon.desktop` ([XDG Autostart](https://specifications.freedesktop.org/autostart-spec/latest/)).

## Windows

- [Raw Input](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-rawinputdevice) with `RIDEV_INPUTSINK` sees keys while another window has the focus. Nothing is hooked while the computer has the input.
- While a device has the input, `WH_KEYBOARD_LL` and `WH_MOUSE_LL` hooks swallow every event, and the cursor waits in the middle of the primary screen. Windows removes a low-level hook that does not return in time ([LowLevelKeyboardProc](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelkeyboardproc)); the daemon notices the next key that gets through and puts the hooks back.
- The daemon asks for administrator rights when it starts (Windows shows its prompt), because a program that is not elevated can neither see nor block the input of one that is, such as a game run as administrator ([User Interface Privilege Isolation](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-securityoverview)). The window and `hid_share` stay normal programs: the control pipe is open to the same user's normal programs (not to sandboxed Low-integrity ones, not to other users).
- Because it runs as administrator, the daemon does not run `adb` (the program a user-writable file names): for the ADB proxy, run `adb kill-server` yourself, then rescan. It also refuses to start when its settings folder has been turned into a link to another folder, since it would write there with administrator rights.
- The icon is in the notification area ([Shell_NotifyIconW](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyiconw)); Windows may put it behind the ^ arrow until you drag it out. Clicking it opens the window through Explorer, so the window is not elevated.
- While a device has the input, an all but invisible 32x32 window lies under the parked cursor in the middle of the primary screen, so a touchpad's two-finger scroll reaches the device instead of the window behind it.
- `Ctrl+Alt+Del` cannot be taken ([Disabling Shortcut Keys in Games](https://learn.microsoft.com/en-us/windows/win32/dxtecharts/disabling-shortcut-keys-in-games)).
- Phones need a WinUSB driver ([libaoahid PORTING.md](https://github.com/nemarpuc/libaoahid/blob/main/docs/PORTING.md#windows)).
- **Start the daemon at login** registers a Task Scheduler task `hid_share_daemon` that runs it at logon with the highest rights, so no prompt appears then ([Task Scheduler schema](https://learn.microsoft.com/en-us/windows/win32/taskschd/task-scheduler-schema)). The task has no time limit, keeps running on battery and runs at normal priority. Because it gets administrator rights without asking, it is only created when hid_share is installed under Program Files (e.g. `C:\Program Files\hid_share`), where only administrators can replace the program.

## macOS

- One [event tap](https://developer.apple.com/documentation/coregraphics/1454426-cgeventtapcreate). It needs **Accessibility** for `hid_share_daemon` (System Settings > Privacy & Security); the first try opens the system's dialog. If macOS turns the tap off for being slow, it is turned straight back on.
- While a device has the input every event is dropped, and the cursor is hidden and detached from the mouse.
- The icon is in the menu bar ([NSStatusItem](https://developer.apple.com/documentation/appkit/nsstatusitem)); the daemon has no Dock icon.
- Secure Input (a password field is focused) hides keys from every tap, this one included.
- **Start the daemon at login** writes `~/Library/LaunchAgents/io.github.nemarpuc.hid_share.plist`, which also starts it again if it ends with an error ([launchd jobs](https://developer.apple.com/library/archive/documentation/MacOSX/Conceptual/BPSystemStartup/Chapters/CreatingLaunchdJobs.html)).
