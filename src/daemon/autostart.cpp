// SPDX-License-Identifier: MIT
#include "autostart.hpp"

#include "paths.hpp"

#include <cstdlib>
#include <filesystem>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

namespace hids {
namespace {

namespace fs = std::filesystem;

[[maybe_unused]] fs::path home() {
    const char* value = std::getenv("HOME");
    return value != nullptr ? fs::path(value) : fs::path();
}

#ifdef _WIN32
constexpr const char* run_key = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const char* run_value = "hid_share_daemon";
#elif defined(__APPLE__)
fs::path entry() {
    return home() / "Library" / "LaunchAgents" / "io.github.nemarpuc.hid_share.plist";
}
#else
fs::path entry() {
    const char* base = std::getenv("XDG_CONFIG_HOME");
    const fs::path root = base != nullptr && base[0] != '\0' ? fs::path(base) : home() / ".config";
    return root / "autostart" / "hid_share_daemon.desktop";
}
#endif

} // namespace

bool autostart_enabled() {
#ifdef _WIN32
    HKEY key = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, run_key, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;
    const bool present =
        RegQueryValueExA(key, run_value, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(key);
    return present;
#else
    std::error_code error;
    return fs::exists(entry(), error);
#endif
}

std::string set_autostart(const bool on, const std::string& daemon) {
#ifdef _WIN32
    HKEY key = nullptr;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, run_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS)
        return "the Run key could not be opened";
    LONG result = ERROR_SUCCESS;
    if (on) {
        const std::string line = "\"" + daemon + "\"";
        result =
            RegSetValueExA(key, run_value, 0, REG_SZ, reinterpret_cast<const BYTE*>(line.c_str()),
                           static_cast<DWORD>(line.size() + 1));
    } else {
        result = RegDeleteValueA(key, run_value);
        if (result == ERROR_FILE_NOT_FOUND)
            result = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return result == ERROR_SUCCESS ? std::string() : "the Run key could not be changed";
#else
    const fs::path path = entry();
    std::error_code error;
    if (!on) {
        fs::remove(path, error);
        return error ? error.message() : std::string();
    }
    fs::create_directories(path.parent_path(), error);
#ifdef __APPLE__
    const std::string text =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n"
        "  <key>Label</key><string>io.github.nemarpuc.hid_share</string>\n"
        "  <key>ProgramArguments</key><array><string>" +
        daemon +
        "</string></array>\n"
        "  <key>RunAtLoad</key><true/>\n"
        "  <key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>\n"
        "</dict>\n</plist>\n";
#else
    // The Exec key quotes a path with spaces (Desktop Entry Specification, "The Exec key").
    const std::string text = "[Desktop Entry]\nType=Application\nName=hid_share daemon\n"
                             "Exec=\"" +
                             daemon +
                             "\"\nTerminal=false\nNoDisplay=true\n"
                             "X-GNOME-Autostart-enabled=true\n";
#endif
    return write_file(path.string(), text) ? std::string()
                                           : path.string() + " could not be written";
#endif
}

} // namespace hids
