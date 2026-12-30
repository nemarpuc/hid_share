// SPDX-License-Identifier: MIT
//
// hid_share_daemon: the background process. It has no window; everything goes
// through the control endpoint.
//
// Started without arguments it is a supervisor: it runs itself again with
// --worker, which does the work, and starts the worker again whenever it ends
// other than through `quit` (a crash included). The system gives the keyboard
// and mouse back when a process ends, so a crash never leaves them taken.
//
// The supervisor also shows the tray icon (src/tray), which opens the window.
#include "control.hpp"
#include "daemon.hpp"
#include "paths.hpp"
#include "process.hpp"
#include "tray.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

// A worker that ends this soon after it started counts toward a fast restart
// loop; after `burst` of them in a row the supervisor waits longer.
constexpr auto short_run = std::chrono::seconds(30);
constexpr int burst = 5;
constexpr auto restart_wait = std::chrono::seconds(1);
constexpr auto burst_wait = std::chrono::seconds(15);

std::string log_path() {
    return (std::filesystem::path(hids::settings_dir()) / "daemon.log").string();
}

void supervisor_log(const std::string& text) {
    const auto stamp = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char clock[16] = "";
    if (const std::tm* local = std::localtime(&stamp))
        std::strftime(clock, sizeof clock, "%H:%M:%S", local);
    std::ofstream(log_path(), std::ios::app) << clock << " " << text << "\n";
    std::fprintf(stderr, "hid_share: %s\n", text.c_str());
}

bool already_running() {
    std::string answer;
    return hids::control_request("status", answer);
}

#ifdef _WIN32
hids::Daemon* running = nullptr;

BOOL WINAPI console_handler(DWORD) {
    if (running != nullptr)
        running->quit();
    return TRUE;
}
#endif

// An elevated daemon writes nothing through a settings folder that has become
// a link (docs/PLATFORMS.md). Says so, where it can be seen, and is true then.
bool refuse_unsafe_settings() {
    const std::string reason = hids::unsafe_settings_reason();
    if (reason.empty())
        return false;
    std::fprintf(stderr, "hid_share: %s\n", reason.c_str());
#ifdef _WIN32
    MessageBoxA(nullptr, reason.c_str(), "hid_share_daemon", MB_OK | MB_ICONERROR);
#endif
    return true;
}

int run_worker() {
    if (refuse_unsafe_settings())
        return 3;
#ifndef _WIN32
    // Signals are taken by one thread below; every other thread, including
    // the ones libraries start, inherits the mask and never sees them.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
#endif

    hids::Daemon daemon;
    hids::ControlServer control;
    const std::string error =
        control.start([&daemon](const std::string& line) { return daemon.command(line); });
    if (!error.empty()) {
        // One daemon per user. A second start is no failure.
        if (already_running()) {
            std::fputs("hid_share: the daemon is already running\n", stderr);
            return 0;
        }
        std::fprintf(stderr, "hid_share: %s\n", error.c_str());
        return 1;
    }

#ifdef _WIN32
    running = &daemon;
    SetConsoleCtrlHandler(console_handler, TRUE);
#else
    std::thread([&daemon, signals] {
        int received = 0;
        sigwait(&signals, &received);
        daemon.quit();
    }).detach();
#endif

    const int code = daemon.run();
    control.stop();
#ifdef _WIN32
    running = nullptr;
#endif
    return code;
}

#ifdef _WIN32

// Starts the worker; its exit code, or a description when it could not start.
bool run_child(const std::wstring& program, DWORD& code) {
    std::wstring line = L"\"" + program + L"\" --worker";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &startup, &info))
        return false;
    CloseHandle(info.hThread);
    WaitForSingleObject(info.hProcess, INFINITE);
    code = 1;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    return true;
}

int supervise() {
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return run_worker();
    const std::wstring program(buffer, length);
    int fast = 0;
    for (;;) {
        const auto started = std::chrono::steady_clock::now();
        DWORD code = 0;
        if (!run_child(program, code)) {
            supervisor_log("the worker could not be started");
            return 1;
        }
        if (code == 0 || code == 3)
            return static_cast<int>(code);
        char text[64];
        std::snprintf(text, sizeof text, "the daemon ended (code 0x%08lX); starting it again",
                      static_cast<unsigned long>(code));
        supervisor_log(text);
        fast = std::chrono::steady_clock::now() - started < short_run ? fast + 1 : 0;
        std::this_thread::sleep_for(fast >= burst ? burst_wait : restart_wait);
    }
}

#else

std::atomic<pid_t> g_child{0};
std::atomic<bool> g_stopping{false};

int supervise(const sigset_t& signals) {
    const std::string program = hids::executable_path();
    if (program.empty())
        return run_worker();
    // Signals for the supervisor stop the worker too, and then the supervisor.
    std::thread([signals] {
        int received = 0;
        sigwait(&signals, &received);
        g_stopping.store(true);
        const pid_t child = g_child.load();
        if (child > 0)
            kill(child, SIGTERM);
    }).detach();

    int fast = 0;
    while (!g_stopping.load()) {
        const auto started = std::chrono::steady_clock::now();
        const pid_t child = fork();
        if (child < 0) {
            supervisor_log(std::string("the worker could not be started: ") + std::strerror(errno));
            return 1;
        }
        if (child == 0) {
            sigset_t none;
            sigemptyset(&none);
            pthread_sigmask(SIG_SETMASK, &none, nullptr);
            execl(program.c_str(), program.c_str(), "--worker", static_cast<char*>(nullptr));
            _exit(127);
        }
        g_child.store(child);
        // A signal that came between the check above and the fork.
        if (g_stopping.load())
            kill(child, SIGTERM);
        int status = 0;
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
        g_child.store(0);
        if (g_stopping.load() || (WIFEXITED(status) && WEXITSTATUS(status) == 0))
            return 0;
        // The worker refused to run (unsafe settings): starting it again would not help.
        if (WIFEXITED(status) && WEXITSTATUS(status) == 3)
            return 3;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 127) {
            supervisor_log("the worker could not be run: " + program);
            return 1;
        }
        supervisor_log(WIFSIGNALED(status)
                           ? "the daemon ended (signal " + std::to_string(WTERMSIG(status)) +
                                 "); starting it again"
                           : "the daemon ended (code " + std::to_string(WEXITSTATUS(status)) +
                                 "); starting it again");
        fast = std::chrono::steady_clock::now() - started < short_run ? fast + 1 : 0;
        const auto until =
            std::chrono::steady_clock::now() + (fast >= burst ? burst_wait : restart_wait);
        while (!g_stopping.load() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return 0;
}

#endif

// Opens the window. On Windows the daemon runs as administrator while the
// window need not: Explorer starts it, as the user's own programs are started.
void open_window() {
    const std::filesystem::path folder =
        std::filesystem::path(hids::executable_path()).parent_path();
#ifdef _WIN32
    // The window is open already: brought to the front from here, since the
    // click on the icon lets this process take the foreground.
    if (const HWND open = FindWindowW(L"GLFW30", L"hid_share")) {
        ShowWindow(open, IsIconic(open) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(open);
        return;
    }
    // Explorer starts it, so it may take the foreground in its turn.
    AllowSetForegroundWindow(ASFW_ANY);
    const std::filesystem::path gui = folder / "hid_share_gui.exe";
    char windows[MAX_PATH];
    const UINT length = GetWindowsDirectoryA(windows, MAX_PATH);
    const std::string explorer = length != 0 && length < MAX_PATH
                                     ? (std::filesystem::path(windows) / "explorer.exe").string()
                                     : std::string("explorer.exe");
    const bool started =
        std::filesystem::exists(gui) && hids::spawn_detached({explorer, gui.string()});
#else
    const std::filesystem::path gui = folder / "hid_share_gui";
    const bool started = std::filesystem::exists(gui) && hids::spawn_detached({gui.string()});
#endif
    if (!started)
        supervisor_log("the window could not be opened: " + gui.string());
}

// Asks the worker to quit; the supervisor then ends and takes the icon away.
void request_quit() {
    std::thread([] {
        std::string ignored;
        static_cast<void>(hids::control_request("quit", ignored));
    }).detach();
}

// Runs `supervise` on a thread of its own while this thread shows the tray
// icon (macOS wants it on the main thread). Without a tray it just waits.
int with_tray(const std::function<int()>& supervise_fn) {
    std::atomic<int> code{0};
    std::thread worker([&] {
        code.store(supervise_fn());
        hids::stop_tray();
    });
    hids::TrayActions actions;
    actions.open = [] {
        hids::reap_detached();
        open_window();
    };
    actions.quit = request_quit;
    std::string why;
    const bool shown = hids::run_tray(actions, why);
    if (!why.empty())
        supervisor_log(std::string(shown ? "tray: " : "no tray icon: ") + why);
    worker.join();
    return code.load();
}

} // namespace

#ifdef _WIN32
// Per-monitor DPI aware, so screen positions are real pixels everywhere: the
// mouse hook reports them so, and in a process Windows scales, the parked
// cursor's position would be scaled too and every move read off by the
// difference. Windows 10 1703 and later; older ones keep system awareness.
static void use_real_pixels() {
    using SetContext = BOOL(WINAPI*)(HANDLE);
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        const auto set = reinterpret_cast<SetContext>(
            reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        if (set != nullptr && set(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4))))
            return;
    }
    SetProcessDPIAware();
}
#endif

#ifdef _WIN32
// The process that forwards input runs ahead of a busy game, the USB library's
// own threads included, and is never slowed down to save power (Windows 11
// does that to processes without a visible window).
static void favour_input() {
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);
}
#endif

int main(const int argc, char** argv) {
#ifdef _WIN32
    use_real_pixels();
#endif
    if (argc > 1 && (std::strcmp(argv[1], "--version") == 0 || std::strcmp(argv[1], "-V") == 0)) {
        std::puts("hid_share_daemon " HID_SHARE_VERSION);
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "--worker") == 0) {
#ifdef _WIN32
        favour_input();
#endif
        return run_worker();
    }
    if (argc > 1) {
        std::puts("usage: hid_share_daemon [--version]\n"
                  "Runs in the background; control it with hid_share or hid_share_gui.");
        return std::strcmp(argv[1], "--help") == 0 ? 0 : 2;
    }
    if (already_running()) {
        std::fputs("hid_share: the daemon is already running\n", stderr);
        return 0;
    }
    if (refuse_unsafe_settings())
        return 3;
    // Each start begins the log afresh; restarts after a crash add to it.
    {
        std::ofstream fresh(log_path(), std::ios::trunc);
    }
#ifdef _WIN32
    return with_tray([] { return supervise(); });
#else
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    return with_tray([&signals] { return supervise(signals); });
#endif
}
