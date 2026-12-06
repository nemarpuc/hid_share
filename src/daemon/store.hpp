// SPDX-License-Identifier: MIT
#pragma once

#include "hid_share/config.hpp"

#include <string>

namespace hids {

// The folder with one file per device, "device" under the settings folder.
[[nodiscard]] std::string devices_dir();
// The file a device with that serial is kept in.
[[nodiscard]] std::string device_file_path(const std::string& serial);

// Reads config.ini and every file under device/. A first run writes config.ini.
// Empty on success, else which file and what is wrong; out is then unchanged.
// Lines this version does not use are named in `ignored`.
[[nodiscard]] std::string load_store(Config& out, std::string* ignored = nullptr);

} // namespace hids
