// SPDX-License-Identifier: MIT
#include "store.hpp"

#include "paths.hpp"

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <vector>

namespace hids {

std::string devices_dir() { return (std::filesystem::path(settings_dir()) / "device").string(); }

std::string device_file_path(const std::string& serial) {
    return (std::filesystem::path(devices_dir()) / (serial + ".ini")).string();
}

std::string load_store(Config& out, std::string* ignored) {
    std::error_code made;
    std::filesystem::create_directories(devices_dir(), made);
    const std::string path = config_file_path();
    std::string text;
    std::string skipped;
    Config config;
    if (read_file(path, text)) {
        std::string here;
        const std::string error = parse_globals(text, config, &here);
        if (!error.empty())
            return path + ": " + error;
        if (!here.empty())
            skipped += "config.ini: " + here;
    } else if (!write_file(path, format_globals(config))) {
        return path + " could not be written";
    }
    std::error_code walk;
    std::vector<std::filesystem::path> files;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(devices_dir(), walk)) {
        if (entry.path().extension() == ".ini")
            files.push_back(entry.path());
    }
    // The folder's own order differs from run to run; the devices' does not.
    std::sort(files.begin(), files.end());
    if (files.size() > max_devices)
        return "there are more than " + std::to_string(max_devices) + " devices under " +
               devices_dir();
    for (const std::filesystem::path& file : files) {
        DeviceConfig device;
        if (!read_file(file.string(), text))
            return file.string() + " could not be read";
        std::string here;
        const std::string error = parse_device(text, device, &here);
        if (!error.empty())
            return file.string() + ": " + error;
        // A file written by hand may leave the serial out: its name says it.
        if (device.serial.empty())
            device.serial = file.stem().string();
        if (!valid_serial(device.serial))
            return file.string() + ": the file's name is not a serial";
        if (!here.empty())
            skipped += (skipped.empty() ? "" : "; ") + file.filename().string() + ": " + here;
        config.devices.push_back(std::move(device));
    }
    if (const std::string error = validate_config(config); !error.empty())
        return error;
    out = std::move(config);
    if (ignored != nullptr)
        *ignored = skipped;
    return {};
}

} // namespace hids
