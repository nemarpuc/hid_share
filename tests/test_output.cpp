// SPDX-License-Identifier: MIT
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "third_party/doctest.h"

#include "adb.hpp"
#include "paths.hpp"
#include "store.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace hids;

namespace {

std::string write_fake_adb(const std::filesystem::path& folder, const std::string& body) {
    std::filesystem::create_directories(folder);
    const std::filesystem::path script = folder / "adb";
    std::ofstream(script) << "#!/bin/sh\n" << body;
    std::filesystem::permissions(script, std::filesystem::perms::owner_all);
    return script.string();
}

} // namespace

TEST_CASE("the settings are in one folder, a device's file is named after its serial") {
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / "hid_share_test_settings";
    setenv("HID_SHARE_SETTINGS_DIR", folder.c_str(), 1);
    REQUIRE(settings_dir() == folder.string());
    std::filesystem::remove_all(folder);
    CHECK(config_file_path() == (folder / "config.ini").string());
    CHECK(device_file_path("R5CX") == (folder / "device" / "R5CX.ini").string());

    // A first load writes config.ini.
    Config config;
    CHECK(load_store(config).empty());
    CHECK(std::filesystem::exists(folder / "config.ini"));
    CHECK(config.devices.empty());

    // A file written by hand: the serial comes from its name, the rest is defaults.
    std::ofstream(folder / "device" / "R5CX.ini") << "[device]\nlink = aoa\n[touch]\non = 1\n";
    std::string ignored;
    REQUIRE(load_store(config, &ignored).empty());
    REQUIRE(config.devices.size() == 1);
    CHECK(config.devices[0].serial == "R5CX");
    CHECK(ignored == "R5CX.ini: [touch] on");

    // Two devices with one shortcut are refused, and the old config stays.
    std::ofstream(folder / "device" / "A.ini") << "[device]\nlink = aoa\nswitch_key = f1\n";
    std::ofstream(folder / "device" / "B.ini") << "[device]\nlink = aoa\nswitch_key = f1\n";
    CHECK_FALSE(load_store(config).empty());
    CHECK(config.devices.size() == 1);
    std::filesystem::remove_all(folder);
}

TEST_CASE("the state text keeps one value per key") {
    std::string text;
    text = state_set(text, "a", "1");
    text = state_set(text, "b", "2");
    text = state_set(text, "a", "3");
    CHECK(state_get(text, "a") == "3");
    CHECK(state_get(text, "b") == "2");
    text = state_set(text, "b", "");
    CHECK(state_get(text, "b").empty());
}

TEST_CASE("kill_server says whether adb ran and stopped its server") {
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / "hid_share_test_adb_kill";
    std::filesystem::remove_all(folder);
    const Adb stopped(write_fake_adb(folder, "[ \"$1\" = kill-server ] && exit 0\nexit 1\n"));
    CHECK(stopped.kill_server());
    const Adb failing(write_fake_adb(folder, "exit 1\n"));
    CHECK_FALSE(failing.kill_server());
    const Adb missing((folder / "no_such_adb").string());
    CHECK_FALSE(missing.kill_server());
    std::filesystem::remove_all(folder);
}
