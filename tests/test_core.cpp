// SPDX-License-Identifier: MIT
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "third_party/doctest.h"

#include "held.hpp"
#include "hid_share/config.hpp"
#include "hid_share/ini_edit.hpp"
#include "hid_share/keymap.hpp"
#include "hid_share/scroll.hpp"

using namespace hids;

TEST_CASE("touchpad fractions become whole notches early and turn around at once") {
    Notches notches;
    // A quarter notch is not enough, half a notch is one; nothing is lost.
    CHECK(notches.take(0.25) == 0);
    CHECK(notches.take(0.25) == 1);
    CHECK(notches.take(0.25) == 0);
    CHECK(notches.take(0.5) == 0);
    CHECK(notches.take(0.25) == 1);
    // What one direction left over does not delay the other.
    CHECK(notches.take(0.25) == 0);
    CHECK(notches.take(-0.5) == -1);
    // A wheel's whole notches go through as they are.
    notches.reset();
    CHECK(notches.take(1.0) == 1);
    CHECK(notches.take(-1.0) == -1);
    CHECK(notches.take(0.0) == 0);
}

TEST_CASE("a device file needs only what it changes") {
    DeviceConfig device;
    REQUIRE(parse_device("[device]\nlink = mim\n[mim]\nport = /dev/ttyACM0\n", device).empty());
    CHECK(device.enabled);
    CHECK(device.link == LinkKind::mim);
    CHECK(device.mim.port == "/dev/ttyACM0");
    CHECK(device.mim.baud == baud_fastest);
    CHECK(device.mim.vendor_id == 0x1209);
    CHECK(device.mim.product_id == 0x0001);
    CHECK(device.mim.manufacturer == "hid_share");
    CHECK(device.switch_key.empty());
}

TEST_CASE("a device file round-trips") {
    DeviceConfig device;
    device.serial = "mim-ttyACM0";
    device.name = "Laptop";
    device.link = LinkKind::mim;
    device.switch_key = "ctrl+alt+2";
    device.mim.port = "/dev/ttyACM0";
    device.mim.baud = 921600;
    device.mim.vendor_id = 0x046D;
    device.mim.product_id = 0xC52B;
    device.mim.manufacturer = "Logitech";
    device.mim.product = "USB Receiver";
    device.mim.serial = "1234";
    DeviceConfig again;
    REQUIRE(parse_device(format_device(device), again).empty());
    CHECK(again.serial == device.serial);
    CHECK(again.name == device.name);
    CHECK(again.switch_key == device.switch_key);
    CHECK(again.mim == device.mim);

    DeviceConfig phone;
    phone.serial = "R5CX";
    phone.link = LinkKind::aoa;
    phone.adb_proxy = true;
    phone.adb_port = 7000;
    REQUIRE(parse_device(format_device(phone), again).empty());
    CHECK(again.adb_proxy);
    CHECK(again.adb_port == 7000);
}

TEST_CASE("lines of older versions are skipped and named, bad values are refused") {
    DeviceConfig device;
    std::string ignored;
    REQUIRE(parse_device("[device]\nlink = aoa\n[placement]\nside = left\n[detected]\nwidth = 9\n",
                         device, &ignored)
                .empty());
    CHECK(ignored == "[placement] side, [detected] width");
    CHECK_FALSE(parse_device("[usb]\nvendor_id = 0x10000\n", device).empty());
    CHECK_FALSE(parse_device("[device]\nswitch_key = ctrl+nothing\n", device).empty());
    CHECK_FALSE(parse_device("[device]\nlink = mim\n[adb]\nproxy = true\n", device).empty());
    CHECK_FALSE(parse_device("[device]\nname = a=b\n", device).empty());
}

TEST_CASE("two devices may not share a switch key, a name or a port") {
    Config config;
    DeviceConfig a;
    a.serial = "A";
    a.link = LinkKind::aoa;
    a.switch_key = "ctrl+alt+1";
    DeviceConfig b = a;
    b.serial = "B";
    config.devices = {a, b};
    CHECK(validate_config(config).find("same switch key") != std::string::npos);
    config.devices[1].switch_key = "Ctrl + Alt + 2";
    CHECK(validate_config(config).empty());
    config.devices[1].name = "A";
    CHECK_FALSE(validate_config(config).empty());
}

TEST_CASE("a new device gets the first free shortcut") {
    Config config;
    CHECK(free_switch_key(config) == "ctrl+alt+1");
    DeviceConfig a;
    a.serial = "A";
    a.switch_key = "alt+ctrl+1";
    config.devices.push_back(a);
    CHECK(free_switch_key(config) == "ctrl+alt+2");
}

TEST_CASE("hotkeys read back as they are written") {
    for (const char* text : {"ctrl+alt+1", "shift+f12", "meta+space", "ctrl+mouse4", "mouse5",
                             "alt+kp_5", "ctrl+grave", "pause", "key_87", "f24"}) {
        Hotkey hotkey;
        INFO(text);
        REQUIRE(parse_hotkey(text, hotkey));
        CHECK(hotkey.set());
        CHECK(format_hotkey(hotkey) == text);
    }
    Hotkey hotkey;
    CHECK(parse_hotkey("", hotkey));
    CHECK_FALSE(hotkey.set());
    CHECK_FALSE(parse_hotkey("ctrl+alt", hotkey));
    CHECK_FALSE(parse_hotkey("mouse1", hotkey));
    CHECK_FALSE(parse_hotkey("key_e0", hotkey));
    REQUIRE(parse_hotkey("Win + Q", hotkey));
    CHECK(format_hotkey(hotkey) == "meta+q");
}

TEST_CASE("a key the table does not name is written by its usage") {
    CHECK(format_hotkey({mod_ctrl, 0x87}) == "ctrl+key_87");
    CHECK(format_hotkey({0, hotkey_button + 4}) == "mouse4");
}

TEST_CASE("IniText changes one key and keeps the rest") {
    IniText text("[device]\nname = x\nlink = mim\n\n[mim]\nport = /dev/a\n");
    text.set("device", "switch_key", "ctrl+alt+3");
    text.set("mim", "port", "/dev/b");
    DeviceConfig device;
    REQUIRE(parse_device(text.str(), device).empty());
    CHECK(device.name == "x");
    CHECK(device.switch_key == "ctrl+alt+3");
    CHECK(device.mim.port == "/dev/b");
}

TEST_CASE("serials and names are checked") {
    CHECK(valid_serial("R5CX20ABCDE"));
    CHECK_FALSE(valid_serial("com1"));
    CHECK_FALSE(valid_serial(".hidden"));
    CHECK_FALSE(valid_serial("a/b"));
    CHECK(mim_serial_of("/dev/ttyACM0") == "mim-ttyACM0");
    CHECK(mim_serial_of("COM3") == "mim-COM3");
    CHECK(valid_name("Living room TV"));
    CHECK_FALSE(valid_name("a;b"));
}

TEST_CASE("what is held when the input is taken is released to the computer") {
    Held<9> held;
    CHECK(held.change(1, true));
    CHECK_FALSE(held.change(1, true)); // a repeat
    CHECK_FALSE(held.change(0, true)); // never a button
    CHECK_FALSE(held.change(9, true)); // out of range
    held.begin_grab();
    // The hook catches the release: it goes to the computer and is reported once.
    CHECK(held.computer_release(1, false));
    CHECK(held.change(1, false));
    CHECK_FALSE(held.down(1));
    // The next click is the device's.
    CHECK_FALSE(held.computer_release(1, true));
    CHECK(held.change(1, true));
    CHECK_FALSE(held.computer_release(1, false));
    CHECK(held.change(1, false));
}

TEST_CASE("a release queued before the switch does not hand the next one to the computer") {
    Held<9> held;
    CHECK(held.change(1, true));
    held.begin_grab();
    // The release came by the watching path, made before the input was taken.
    CHECK(held.queued_release(1, false));
    CHECK(held.change(1, false));
    // The next click, caught by the hook, is the device's: press and release.
    CHECK_FALSE(held.computer_release(1, true));
    CHECK(held.change(1, true));
    CHECK_FALSE(held.computer_release(1, false));
    CHECK(held.change(1, false));
    CHECK_FALSE(held.queued_release(1, false));
}

TEST_CASE("a press caught after a missed release belongs to the device") {
    Held<256> held;
    CHECK(held.change(30, true));
    held.begin_grab();
    // The release was never seen: the next press is the device's, and so is
    // its release.
    CHECK_FALSE(held.computer_release(30, true));
    CHECK(held.change(30, true));
    CHECK_FALSE(held.computer_release(30, false));
    CHECK(held.change(30, false));
    // Nothing was held at the switch: nothing goes to the computer.
    CHECK_FALSE(held.computer_release(31, false));
    CHECK_FALSE(held.queued_release(31, false));
}
