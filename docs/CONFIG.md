# Configuration

The settings folder is next to the programs when this user owns it and nobody else can write to it; otherwise `~/.config/hid_share` (Linux), `~/Library/Application Support/hid_share` (macOS) or `%APPDATA%\hid_share` (Windows). `HID_SHARE_SETTINGS_DIR` overrides it. **Open the settings folder** in the window opens it.

```
config.ini            shared values (written on the first run)
device/<serial>.ini   one file per device
daemon.log            the daemon's log
```

Every key may be left out: the value in the tables is then used. After editing, press **Reload** (or `hid_share reload`). A key this version does not know is skipped and named in the window, so a file from an older version still loads.

A phone's serial is its USB serial number; a board's is `mim-` and its port's name (`mim-ttyACM0`, `mim-COM3`). A file that has no `serial` takes it from its own name.

## device/&lt;serial&gt;.ini

| Section | Key | Default | |
|---|---|---|---|
| `[device]` | `serial` | the file's name | |
| | `name` | the serial | shown in the window, usable in commands |
| | `enabled` | `true` | opened whenever it is plugged in |
| | `link` | none | `mim` (a board) or `aoa` (a phone); **Add** writes it |
| | `switch_key` | none | e.g. `ctrl+alt+1`, `shift+f5`, `meta+space`, `mouse4`, `key_87` |
| `[mim]` | `port` | none | the board's serial port, e.g. `/dev/ttyACM0`, `COM3` |
| | `baud` | `fastest` | or a number |
| `[usb]` | `vendor_id` | `0x1209` | what the board announces to the other machine |
| | `product_id` | `0x0001` | 1209:0001 is the [pid.codes](https://pid.codes/1209/0001/) test id |
| | `manufacturer` | `hid_share` | UTF-8, at most 126 characters |
| | `product` | `hid_share` | |
| | `serial` | none | |
| `[adb]` | `proxy` | `false` | phones only: serve the phone's ADB interface |
| | `port` | from `first_port` | |

Two devices may not share a name, a switch key, a serial port or an ADB port.

Shortcut names: `ctrl`, `shift`, `alt`, `meta` (`win`, `cmd`), joined with `+`; then one key: a letter, a digit, `f1`–`f24`, `space`, `enter`, `esc`, `tab`, `backspace`, `insert`, `delete`, `home`, `end`, `pageup`, `pagedown`, `up`, `down`, `left`, `right`, `pause`, `printscreen`, `capslock`, `numlock`, `menu`, `kp_0`–`kp_9`, punctuation (`minus`, `equal`, `grave`, ...), `mouse4`–`mouse8`, or `key_XX` for any other HID keyboard usage.

## config.ini

| Section | Key | Default | |
|---|---|---|---|
| `[daemon]` | `auto_connect` | `true` | open a device that has a file as soon as it is found (also right after login); `false`: only on **Look for devices** |
| `[adb]` | `kill_server` | `true` | stop the adb server so a proxy can take a phone |
| | `path` | `adb` | the adb program |
| | `first_port` | `6555` | the first proxy port |
