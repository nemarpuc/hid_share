// SPDX-License-Identifier: MIT
// What each system does for real. The control endpoint on every system; on
// Windows also the tray icon's clicks, and the keyboard and mouse backend with
// input made by SendInput (CI runs it on a real Windows desktop).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "third_party/doctest.h"

#include "capture.hpp"
#include "control.hpp"
#include "tray.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
// After windows.h, which it needs.
#include <shellapi.h>
#else
#include <stdlib.h>
#include <unistd.h>
#endif

using namespace hids;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {

// A private endpoint for this test, so a daemon that runs is not met.
struct Endpoint {
    Endpoint() {
#ifndef _WIN32
        folder = (std::filesystem::temp_directory_path() /
                  ("hid_share_platform_" + std::to_string(getpid())))
                     .string();
        std::filesystem::create_directories(folder);
        std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
        setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
#endif
    }
    ~Endpoint() {
        if (!folder.empty())
            std::filesystem::remove_all(folder);
    }
    std::string folder;
};

std::string answer_to(const std::string& line) {
    if (line == "slow")
        std::this_thread::sleep_for(milliseconds(1500));
    if (line == "status")
        return "protocol=4\nstate=pc\n";
    return "echo " + line;
}

} // namespace

TEST_CASE("control requests are answered at once and whole") {
    const Endpoint endpoint;
    ControlServer server;
    REQUIRE(server.start(answer_to).empty());

    // One after another, as the window polls: each in well under the old 2 s.
    for (int i = 0; i < 20; ++i) {
        const auto before = steady_clock::now();
        std::string answer;
        REQUIRE(control_request("status", answer));
        CHECK(steady_clock::now() - before < milliseconds(300));
        CHECK(answer == "protocol=4\nstate=pc\n");
    }

    // Many at once: none is refused as if no daemon ran.
    std::atomic<int> failed{0};
    std::vector<std::thread> clients;
    for (int t = 0; t < 8; ++t) {
        clients.emplace_back([&failed, t] {
            for (int i = 0; i < 15; ++i) {
                const std::string line = "n" + std::to_string(t) + "_" + std::to_string(i);
                std::string answer;
                if (!control_request(line, answer) || answer != "echo " + line)
                    ++failed;
            }
        });
    }
    for (std::thread& client : clients)
        client.join();
    CHECK(failed.load() == 0);

    // A slow command does not hold up a status.
    std::string slow;
    std::thread waiting([&] { CHECK(control_request("slow", slow)); });
    std::this_thread::sleep_for(milliseconds(100));
    const auto before = steady_clock::now();
    std::string status;
    REQUIRE(control_request("status", status));
    CHECK(steady_clock::now() - before < milliseconds(500));
    CHECK(status == "protocol=4\nstate=pc\n");
    waiting.join();
    CHECK(slow == "echo slow");

    // A long answer arrives whole.
    server.stop();
    ControlServer big;
    REQUIRE(big.start([](const std::string&) { return std::string(200000, 'x'); }).empty());
    std::string answer;
    REQUIRE(control_request("big", answer));
    CHECK(answer.size() == 200000);
    big.stop();

    // With no server the request fails, and does so quickly.
    const auto none = steady_clock::now();
    CHECK_FALSE(control_request("status", answer));
    CHECK(steady_clock::now() - none < milliseconds(1000));
}

#ifdef _WIN32

namespace {

constexpr UINT tray_message = WM_APP + 1;

HWND wait_window(const wchar_t* type, const bool visible, const int ms = 2000) {
    for (int i = 0; i < ms / 10; ++i) {
        const HWND found = FindWindowW(type, nullptr);
        if ((found != nullptr && IsWindowVisible(found) != FALSE) == visible)
            return found;
        std::this_thread::sleep_for(milliseconds(10));
    }
    return nullptr;
}

bool menu_shown() {
    const HWND menu = FindWindowW(L"#32768", nullptr);
    return menu != nullptr && IsWindowVisible(menu) != FALSE;
}

} // namespace

TEST_CASE("Windows tray: one click opens the window once, the menu shows once") {
    std::atomic<int> opened{0};
    std::atomic<int> quit{0};
    TrayActions actions;
    actions.open = [&] { ++opened; };
    actions.quit = [&] { ++quit; };
    std::string why;
    std::thread tray([&] { CHECK(run_tray(actions, why)); });
    HWND window = nullptr;
    for (int i = 0; i < 200 && window == nullptr; ++i) {
        window = FindWindowW(L"hid_share_tray", nullptr);
        std::this_thread::sleep_for(milliseconds(10));
    }
    REQUIRE(window != nullptr);

    // A left click, as the shell sends it with NOTIFYICON_VERSION_4.
    const auto event = [&](const UINT what) {
        DWORD_PTR ignored = 0;
        return SendMessageTimeoutW(window, tray_message, 0, MAKELPARAM(what, 1), SMTO_NORMAL, 2000,
                                   &ignored) != 0;
    };
    CHECK(event(WM_LBUTTONDOWN));
    CHECK(event(WM_LBUTTONUP));
    CHECK(event(NIN_SELECT));
    CHECK(opened.load() == 1);
    CHECK(event(NIN_KEYSELECT));
    CHECK(opened.load() == 2);

    // A right click: the buttons alone show nothing...
    CHECK(event(WM_RBUTTONDOWN));
    CHECK(event(WM_RBUTTONUP));
    std::this_thread::sleep_for(milliseconds(300));
    CHECK_FALSE(menu_shown());
    // ...the menu comes with WM_CONTEXTMENU (posted: the menu waits for a choice).
    PostMessageW(window, tray_message, 0, MAKELPARAM(WM_CONTEXTMENU, 1));
    const HWND menu = wait_window(L"#32768", true);
    CHECK(menu != nullptr);
    if (menu != nullptr) {
        PostMessageW(menu, WM_KEYDOWN, VK_ESCAPE, 0);
        CHECK(wait_window(L"#32768", false) == nullptr);
        // Closed, it does not come back.
        std::this_thread::sleep_for(milliseconds(400));
        CHECK_FALSE(menu_shown());
    }
    CHECK(opened.load() == 2);
    CHECK(quit.load() == 0);

    stop_tray();
    tray.join();
    CHECK(FindWindowW(L"hid_share_tray", nullptr) == nullptr);
}

namespace {

struct Event {
    char kind; // k key, b button, m motion, s scroll
    unsigned code;
    bool down;
    bool grabbed;
};

class Recorder final : public CaptureHandler {
  public:
    void motion(double, double) override { add({'m', 0, false, true}); }
    void scroll(double, double) override { add({'s', 0, false, true}); }
    void button(const unsigned button, const bool down, const bool grabbed) override {
        add({'b', button, down, grabbed});
    }
    void key(const HidKey key, const bool down, const bool grabbed) override {
        add({'k', key.usage, down, grabbed});
    }
    void lost() override {}

    // Waits until `count` events have come; returns them all.
    std::vector<Event> wait(const size_t count, const int ms = 2000) {
        for (int i = 0; i < ms / 10; ++i) {
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (events_.size() >= count)
                    return events_;
            }
            std::this_thread::sleep_for(milliseconds(10));
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        return events_;
    }
    void clear() {
        const std::lock_guard<std::mutex> lock(mutex_);
        events_.clear();
    }

  private:
    void add(const Event& event) {
        const std::lock_guard<std::mutex> lock(mutex_);
        events_.push_back(event);
    }
    std::mutex mutex_;
    std::vector<Event> events_;
};

UINT send_key(const WORD scan, const bool down) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wScan = scan;
    input.ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP);
    return SendInput(1, &input, sizeof input);
}

UINT send_mouse(const DWORD flags, const LONG dx = 0, const LONG dy = 0, const DWORD data = 0) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    input.mi.dx = dx;
    input.mi.dy = dy;
    input.mi.mouseData = data;
    return SendInput(1, &input, sizeof input);
}

std::string describe(const std::vector<Event>& events) {
    std::string text;
    for (const Event& event : events) {
        text += event.kind;
        text += std::to_string(event.code);
        text += event.down ? "v" : "^";
        text += event.grabbed ? "G " : "  ";
    }
    return text;
}

// Stops the loop and joins it however the test ends.
struct Loop {
    Capture& capture;
    std::thread thread;
    ~Loop() {
        capture.stop();
        if (thread.joinable())
            thread.join();
    }
};

bool same(const Event& event, const char kind, const unsigned code, const bool down,
          const bool grabbed) {
    return event.kind == kind && event.code == code && event.down == down &&
           event.grabbed == grabbed;
}

} // namespace

TEST_CASE("Windows capture: shortcuts are seen, and a grab takes clicks and keeps the cursor") {
    Recorder recorder;
    std::unique_ptr<Capture> capture = make_capture();
    std::promise<std::string> started;
    Loop loop{*capture, std::thread([&] {
                  started.set_value(capture->start(recorder));
                  capture->run();
              })};
    REQUIRE(started.get_future().get().empty());
    std::this_thread::sleep_for(milliseconds(200));
    const auto on_loop = [&](std::function<bool()> task) {
        std::promise<bool> done;
        capture->post([&] { done.set_value(task()); });
        return done.get_future().get();
    };

    // While the computer has the input, Raw Input sees keys: Shift+F12.
    if (send_key(0x2A, true) == 0) {
        MESSAGE("SendInput is blocked here: the capture test is skipped");
        return;
    }
    send_key(0x58, true);
    send_key(0x58, false);
    send_key(0x2A, false);
    std::vector<Event> events = recorder.wait(4);
    INFO(describe(events));
    REQUIRE(events.size() == 4);
    CHECK(same(events[0], 'k', 0xE1, true, false));
    CHECK(same(events[1], 'k', 0x45, true, false));
    CHECK(same(events[2], 'k', 0x45, false, false));
    CHECK(same(events[3], 'k', 0xE1, false, false));

    // A button held when the input is taken: its release goes to the computer
    // and is not the device's.
    POINT start{};
    GetCursorPos(&start);
    recorder.clear();
    send_mouse(MOUSEEVENTF_LEFTDOWN);
    events = recorder.wait(1);
    REQUIRE(events.size() == 1);
    CHECK(same(events[0], 'b', 1, true, false));
    REQUIRE(on_loop([&] { return capture->grab(); }));
    POINT parked{};
    GetCursorPos(&parked);
    CHECK(parked.x == GetSystemMetrics(SM_CXSCREEN) / 2);
    CHECK(parked.y == GetSystemMetrics(SM_CYSCREEN) / 2);
    // This process's own window lies under the parked cursor, for touchpad
    // scrolls. (A system screen, such as the one over a CI desktop on ARM64,
    // can still lie above any program's window.)
    const HWND under = FindWindowA("hid_share_catcher", nullptr);
    REQUIRE(under != nullptr);
    CHECK(IsWindowVisible(under) != FALSE);
    RECT area{};
    GetWindowRect(under, &area);
    CHECK(PtInRect(&area, parked) != FALSE);
    // A wheel message that reaches it was not swallowed by a hook: the device's.
    recorder.clear();
    PostMessageA(under, WM_MOUSEWHEEL, MAKEWPARAM(0, 30), 0);
    REQUIRE(recorder.wait(1).size() == 1);
    CHECK(recorder.wait(1)[0].kind == 's');
    recorder.clear();
    send_mouse(MOUSEEVENTF_LEFTUP);
    events = recorder.wait(1);
    std::this_thread::sleep_for(milliseconds(300));
    events = recorder.wait(1);
    INFO(describe(events));
    REQUIRE(events.size() == 1);
    CHECK(same(events[0], 'b', 1, false, false));
    recorder.clear();

    // The next click is the device's, press and release; a move another program
    // injects leaves the cursor where it is; the wheel is the device's.
    send_mouse(MOUSEEVENTF_LEFTDOWN);
    send_mouse(MOUSEEVENTF_LEFTUP);
    send_mouse(MOUSEEVENTF_MOVE, 40, 25);
    send_mouse(MOUSEEVENTF_WHEEL, 0, 0, static_cast<DWORD>(WHEEL_DELTA));
    events = recorder.wait(3);
    std::this_thread::sleep_for(milliseconds(300));
    events = recorder.wait(3);
    INFO(describe(events));
    REQUIRE(events.size() == 3);
    CHECK(same(events[0], 'b', 1, true, true));
    CHECK(same(events[1], 'b', 1, false, true));
    CHECK(events[2].kind == 's');
    POINT still{};
    GetCursorPos(&still);
    CHECK(still.x == parked.x);
    CHECK(still.y == parked.y);

    // Keys another program injects go on to the computer and are seen as its.
    recorder.clear();
    send_key(0x2A, true);
    send_key(0x2A, false);
    events = recorder.wait(2);
    INFO(describe(events));
    REQUIRE(events.size() == 2);
    CHECK(same(events[0], 'k', 0xE1, true, false));
    CHECK(same(events[1], 'k', 0xE1, false, false));

    on_loop([&] {
        capture->release();
        return true;
    });
    CHECK(IsWindowVisible(under) == FALSE);
    POINT back{};
    GetCursorPos(&back);
    CHECK(back.x == start.x);
    CHECK(back.y == start.y);

    // The click on the window's switch button: its release is queued for Raw
    // Input while the input is being taken. The next click is still the device's.
    recorder.clear();
    send_mouse(MOUSEEVENTF_LEFTDOWN);
    REQUIRE(recorder.wait(1).size() == 1);
    send_mouse(MOUSEEVENTF_LEFTUP);
    REQUIRE(on_loop([&] { return capture->grab(); }));
    std::this_thread::sleep_for(milliseconds(300));
    events = recorder.wait(2);
    INFO(describe(events));
    // The release is the computer's, seen once, whichever way it came.
    REQUIRE(events.size() == 2);
    CHECK(same(events[1], 'b', 1, false, false));
    recorder.clear();
    send_mouse(MOUSEEVENTF_LEFTDOWN);
    send_mouse(MOUSEEVENTF_LEFTUP);
    events = recorder.wait(2);
    INFO(describe(events));
    REQUIRE(events.size() == 2);
    CHECK(same(events[0], 'b', 1, true, true));
    CHECK(same(events[1], 'b', 1, false, true));
    on_loop([&] {
        capture->release();
        return true;
    });
}

#endif
