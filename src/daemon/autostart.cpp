// SPDX-License-Identifier: MIT
#include "autostart.hpp"

#include "paths.hpp"
#include "process.hpp"

#include <cstdlib>
#include <filesystem>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
// After windows.h, which they need.
#include <knownfolders.h>
#include <shlobj.h>
#endif

namespace hids {
namespace {

namespace fs = std::filesystem;

#ifdef _WIN32
constexpr const char* task_name = "hid_share_daemon";

// schtasks by its full path: the daemon runs elevated, and a bare name would be
// looked for in folders the user can write to.
std::string schtasks() {
    char folder[MAX_PATH];
    const UINT length = GetSystemDirectoryA(folder, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return "schtasks.exe";
    return std::string(folder, length) + "\\schtasks.exe";
}

std::wstring widen(const std::string& text) {
    if (text.empty())
        return {};
    const int size =
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

// The logon task runs the program with administrator rights and no prompt, so
// the program must sit where only administrators can change it: anything that
// can replace it would otherwise get those rights. Program Files is such a
// place by default.
// A path with every link and short name resolved, as the file system has it;
// empty when it cannot be opened.
std::wstring final_path(const std::wstring& path) {
    const HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    wchar_t buffer[MAX_PATH * 2];
    const DWORD length =
        GetFinalPathNameByHandleW(handle, buffer, MAX_PATH * 2, FILE_NAME_NORMALIZED);
    CloseHandle(handle);
    if (length == 0 || length >= MAX_PATH * 2)
        return {};
    return std::wstring(buffer, length);
}

// The logon task runs the program with administrator rights and no prompt, so
// the program must sit where only administrators can change it: anything that
// can replace it would otherwise get those rights. Program Files is such a
// place by default. Its location is taken from the system (the known folder,
// set machine-wide), never from the environment, which the caller controls.
//
// Returns the program's resolved path (a plain drive path) when it is there,
// else empty. The task names this path, the one that was checked, so no link
// on the way can be pointed elsewhere later.
std::wstring in_program_files(const std::wstring& program) {
    std::wstring path = final_path(program);
    // GetFinalPathNameByHandleW gives \\?\C:\...; a network path (\\?\UNC\...) is refused.
    const std::wstring local = L"\\\\?\\";
    if (path.compare(0, local.size(), local) != 0 || path.compare(local.size(), 4, L"UNC\\") == 0)
        return {};
    path.erase(0, local.size());
    for (const KNOWNFOLDERID& id :
         {FOLDERID_ProgramFilesX64, FOLDERID_ProgramFiles, FOLDERID_ProgramFilesX86}) {
        PWSTR found = nullptr;
        if (SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &found) != S_OK) {
            CoTaskMemFree(found);
            continue;
        }
        std::wstring prefix = final_path(found);
        CoTaskMemFree(found);
        if (prefix.compare(0, local.size(), local) != 0)
            continue;
        prefix.erase(0, local.size());
        if (prefix.empty())
            continue;
        if (prefix.back() != L'\\')
            prefix += L'\\';
        if (path.size() > prefix.size() &&
            CompareStringOrdinal(path.c_str(), static_cast<int>(prefix.size()), prefix.c_str(),
                                 static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL)
            return path;
    }
    return {};
}

std::wstring xml_escape(const std::wstring& text) {
    std::wstring out;
    for (const wchar_t c : text) {
        if (c == L'&')
            out += L"&amp;";
        else if (c == L'<')
            out += L"&lt;";
        else if (c == L'>')
            out += L"&gt;";
        else
            out += c;
    }
    return out;
}

// The task (Task Scheduler schema 1.2). The run level makes Windows start the
// daemon elevated at logon without asking; the defaults a plain
// `schtasks /Create /SC ONLOGON` would give are changed where they would stop
// it: no 72-hour limit, no stop on battery, normal priority instead of below
// normal, and a restart if it ever fails.
std::wstring task_xml(const std::wstring& program, const std::wstring& sid) {
    return L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
           L"<Task version=\"1.2\" "
           L"xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
           L"  <RegistrationInfo><Description>hid_share daemon</Description></RegistrationInfo>\r\n"
           L"  <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" +
           sid +
           L"</UserId></LogonTrigger></Triggers>\r\n"
           L"  <Principals><Principal id=\"Author\"><UserId>" +
           sid +
           L"</UserId><LogonType>InteractiveToken</LogonType>"
           L"<RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
           L"  <Settings>\r\n"
           L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n"
           L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n"
           L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n"
           L"    <AllowHardTerminate>true</AllowHardTerminate>\r\n"
           L"    <IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd>"
           L"<RestartOnIdle>false</RestartOnIdle></IdleSettings>\r\n"
           L"    <Enabled>true</Enabled>\r\n"
           L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\r\n"
           L"    <Priority>4</Priority>\r\n"
           L"    "
           L"<RestartOnFailure><Interval>PT1M</Interval><Count>999</Count></RestartOnFailure>\r\n"
           L"  </Settings>\r\n"
           L"  <Actions Context=\"Author\"><Exec><Command>" +
           xml_escape(program) +
           L"</Command></Exec></Actions>\r\n"
           L"</Task>\r\n";
}
#else
fs::path home() {
    const char* value = std::getenv("HOME");
    return value != nullptr ? fs::path(value) : fs::path();
}

#ifdef __APPLE__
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
#endif

} // namespace

bool autostart_enabled() {
#ifdef _WIN32
    const RunResult result = run_process({schtasks(), "/Query", "/TN", task_name}, 10000);
    return result.started && !result.timed_out && result.exit_code == 0;
#else
    std::error_code error;
    return fs::exists(entry(), error);
#endif
}

std::string set_autostart(const bool on) {
    const std::string program = executable_path();
    if (program.empty())
        return "this program's own path is unknown";
#ifdef _WIN32
    RunResult result;
    if (!on) {
        if (!autostart_enabled())
            return {};
        result = run_process({schtasks(), "/Delete", "/TN", task_name, "/F"}, 10000);
    } else {
        wchar_t buffer[MAX_PATH];
        const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
        if (length == 0 || length >= MAX_PATH)
            return "this program's own path is unknown";
        const std::wstring checked = in_program_files(std::wstring(buffer, length));
        if (checked.empty())
            return "to start at login with administrator rights, hid_share has to be in "
                   "Program Files (for example C:\\Program Files\\hid_share), where only "
                   "administrators can change it";
        const std::wstring xml = task_xml(checked, widen(user_sid()));
        // schtasks reads the task from a file in UTF-16 with a byte order mark.
        // The file is new (never one that was there, nor a link), and stays open
        // without write or delete sharing while schtasks reads it, so nothing
        // else can change it in between.
        const fs::path file =
            fs::path(settings_dir()) / ("autostart_task_" + std::to_string(GetCurrentProcessId()) +
                                        "_" + std::to_string(GetTickCount64()) + ".xml");
        const HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                          CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return file.string() + " could not be created";
        std::wstring bytes = L"\xFEFF" + xml;
        DWORD wrote = 0;
        const DWORD size = static_cast<DWORD>(bytes.size() * sizeof(wchar_t));
        if (!WriteFile(handle, bytes.data(), size, &wrote, nullptr) || wrote != size) {
            CloseHandle(handle);
            DeleteFileW(file.c_str());
            return file.string() + " could not be written";
        }
        result = run_process({schtasks(), "/Create", "/TN", task_name, "/XML", file.string(), "/F"},
                             10000);
        CloseHandle(handle);
        DeleteFileW(file.c_str());
    }
    if (!result.started)
        return "schtasks could not be started";
    if (result.timed_out || result.exit_code != 0)
        return "schtasks: " + result.output;
    return {};
#else
    const fs::path path = entry();
    std::error_code error;
    if (!on) {
        fs::remove(path, error);
        return error ? error.message() : std::string();
    }
    fs::create_directories(path.parent_path(), error);
#ifdef __APPLE__
    // KeepAlive with SuccessfulExit false: launchd starts it again only when it
    // ended with an error, so `quit` stops it for good.
    const std::string text =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n"
        "  <key>Label</key><string>io.github.nemarpuc.hid_share</string>\n"
        "  <key>ProgramArguments</key><array><string>" +
        program +
        "</string></array>\n"
        "  <key>RunAtLoad</key><true/>\n"
        "  <key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>\n"
        "  <key>ProcessType</key><string>Interactive</string>\n"
        "</dict>\n</plist>\n";
#else
    // The Exec key quotes a path with spaces (Desktop Entry Specification, "The Exec key").
    const std::string text = "[Desktop Entry]\nType=Application\nName=hid_share daemon\n"
                             "Exec=\"" +
                             program +
                             "\"\nTerminal=false\nNoDisplay=true\n"
                             "X-GNOME-Autostart-enabled=true\n";
#endif
    return write_file(path.string(), text) ? std::string()
                                           : path.string() + " could not be written";
#endif
}

} // namespace hids
