// SPDX-License-Identifier: MIT
// The daemon end to end: a stand-in capture backend feeds it keys, and libmimusb's simulated
// board is the device. Shortcuts switch the input, keys reach the board only while it has it,
// and a learned shortcut is written to the device's file.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "third_party/doctest.h"

#include "control.hpp"
#include "daemon.hpp"
#include "paths.hpp"
#include "store.hpp"

#include <fcntl.h>
#include <stdlib.h>
#include <termios.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

extern "C" {
#include "fake_board.h"
}

using namespace hids;

namespace {

std::string g_pty;

bool start_board() {
    const int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0)
        return false;
    const char* name = ptsname(master);
    if (name == nullptr)
        return false;
    g_pty = name;
    termios tio{};
    tcgetattr(master, &tio);
    cfmakeraw(&tio);
    tcsetattr(master, TCSANOW, &tio);
    fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);
    return fake_board_start(master) == 0;
}

// Runs posted work on its own loop, as a real backend runs its event loop.
class FakeCapture final : public Capture {
  public:
    const char* name() const noexcept override { return "fake"; }
    std::string start(CaptureHandler& handler) override {
        handler_ = &handler;
        return {};
    }
    bool grab() override {
        grabbed = true;
        return true;
    }
    void release() override { grabbed = false; }
    void run() override {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stopped_ || !tasks_.empty(); });
            if (stopped_)
                return;
            std::function<void()> task = std::move(tasks_.front());
            tasks_.pop_front();
            lock.unlock();
            task();
            lock.lock();
        }
    }
    void stop() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
        wake_.notify_all();
    }
    void post(std::function<void()> task) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        tasks_.push_back(std::move(task));
        wake_.notify_all();
    }
    // A key as the system reports it, on the loop's thread.
    void press(const uint16_t usage, const bool down) {
        post([this, usage, down] { handler_->key({usage, false}, down, grabbed.load()); });
    }

    // A media key (Consumer page usage).
    void media(const uint16_t usage, const bool down) {
        post([this, usage, down] { handler_->key({usage, true}, down, grabbed.load()); });
    }

    std::atomic<bool> grabbed{};

  private:
    CaptureHandler* handler_{};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> tasks_;
    bool stopped_{};
};

bool wait_for(Daemon& daemon, const std::string& line) {
    for (int i = 0; i < 200; ++i) {
        if (daemon.command("status").find(line) != std::string::npos)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

bool wait_gone(Daemon& daemon, const std::string& line) {
    for (int i = 0; i < 200; ++i) {
        if (daemon.command("status").find(line) == std::string::npos)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

} // namespace

TEST_CASE("shortcuts move the input, and a learned one is saved") {
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / "hid_share_test_daemon";
    setenv("HID_SHARE_SETTINGS_DIR", folder.c_str(), 1);
    REQUIRE(settings_dir() == folder.string());
    std::filesystem::remove_all(folder);
    REQUIRE(start_board());

    const std::string serial = mim_serial_of(g_pty);
    std::filesystem::create_directories(folder / "device");
    std::ofstream(device_file_path(serial))
        << "[device]\nname = Board\nlink = mim\nswitch_key = ctrl+alt+1\n"
        << "[mim]\nport = " << g_pty << "\nbaud = 3000000\n";

    Daemon daemon;
    auto owned = std::make_unique<FakeCapture>();
    FakeCapture& capture = *owned;
    std::thread runner([&] { daemon.run(std::move(owned)); });

    REQUIRE(wait_for(daemon, "device." + serial + ".state=connected"));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    // A key while the computer has the input never reaches the board.
    fake_board_clear_transfers();
    capture.press(0x04, true);
    capture.press(0x04, false);

    // Ctrl+Alt+1, held with either side's modifiers.
    capture.press(0xE0, true);
    capture.press(0xE6, true);
    capture.press(0x1E, true);
    REQUIRE(wait_for(daemon, "state=device"));
    CHECK(capture.grabbed);
    capture.press(0x1E, false);
    capture.press(0xE0, false);
    capture.press(0xE6, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    fake_transfer_t transfer{};
    // Neither the key typed before nor the shortcut's own keys reached the board.
    CHECK(fake_board_wait_transfer(0x82, &transfer, 0) == 0);

    // Now a key goes to the board.
    capture.press(0x05, true);
    REQUIRE(fake_board_wait_transfer(0x82, &transfer, 2000) != 0);
    bool pressed = false;
    for (size_t i = 0; i < transfer.length; ++i)
        pressed = pressed || transfer.data[i] != 0;
    CHECK(pressed);

    // The same shortcut brings the input back, and the held key is let go of on the board.
    capture.press(0xE4, true);
    capture.press(0xE2, true);
    capture.press(0x1E, true);
    REQUIRE(wait_for(daemon, "state=pc"));
    CHECK_FALSE(capture.grabbed);
    capture.press(0x1E, false);
    capture.press(0xE4, false);
    capture.press(0xE2, false);
    capture.press(0x05, false);

    // Learning: the next combination becomes the shortcut and is written to the file.
    CHECK(daemon.command("learn Board") == "ok");
    capture.press(0xE1, true);
    capture.press(0x3E, true); // F5
    capture.press(0x3E, false);
    capture.press(0xE1, false);
    REQUIRE(wait_for(daemon, "switch_key=shift+f5"));
    std::string text;
    REQUIRE(read_file(device_file_path(serial), text));
    CHECK(text.find("switch_key = shift+f5") != std::string::npos);
    CHECK(text.find("name = Board") != std::string::npos);

    // Escape alone stops learning and keeps the shortcut.
    CHECK(daemon.command("learn Board") == "ok");
    capture.press(0x29, true);
    capture.press(0x29, false);
    CHECK(wait_gone(daemon, "learning="));
    CHECK(daemon.command("status").find("switch_key=shift+f5") != std::string::npos);

    // Switching by command, as the window's button does.
    CHECK(daemon.command("switch Board") == "ok");
    CHECK(capture.grabbed);

    // Volume up reaches the board's media Node, and its release clears it; a
    // repeated press while held sends nothing more.
    fake_board_clear_transfers();
    capture.media(0x00E9, true);
    capture.media(0x00E9, true);
    REQUIRE(fake_board_wait_transfer(0x83, &transfer, 2000) != 0);
    bool volume = false;
    for (size_t i = 0; i < transfer.length; ++i)
        volume = volume || transfer.data[i] != 0;
    CHECK(volume);
    capture.media(0x00E9, false);
    REQUIRE(fake_board_wait_transfer(0x83, &transfer, 2000) != 0);
    bool released = true;
    for (size_t i = 0; i < transfer.length; ++i)
        released = released && transfer.data[i] == 0;
    CHECK(released);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(fake_board_wait_transfer(0x83, &transfer, 0) == 0);
    CHECK(daemon.command("pc") == "ok");
    CHECK_FALSE(capture.grabbed);

    // Automatic connection turned off: it is saved, and a daemon started again
    // leaves the board alone until a scan is asked for.
    CHECK(daemon.command("autoconnect off") == "ok");
    CHECK(daemon.command("status").find("auto_connect=no") != std::string::npos);
    daemon.quit();
    runner.join();

    Daemon again;
    std::thread second([&] { again.run(std::make_unique<FakeCapture>()); });
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(again.command("status").find("device." + serial + ".state=absent") != std::string::npos);
    CHECK(again.command("rescan") == "ok");
    CHECK(wait_for(again, "device." + serial + ".state=connected"));
    again.quit();
    second.join();
    fake_board_stop();
    std::filesystem::remove_all(folder);
}

TEST_CASE("the control endpoint answers a status while a slow command runs") {
    const std::string folder =
        (std::filesystem::temp_directory_path() / ("hid_share_control_" + std::to_string(getpid())))
            .string();
    std::filesystem::create_directories(folder);
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    ControlServer server;
    REQUIRE(server
                .start([](const std::string& line) {
                    if (line == "slow")
                        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                    return line == "status" ? std::string("protocol=4\nstate=pc\n") : "ok";
                })
                .empty());
    std::string slow;
    std::thread waiting([&] { CHECK(control_request("slow", slow)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto before = std::chrono::steady_clock::now();
    std::string status;
    REQUIRE(control_request("status", status));
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::milliseconds(500));
    // The answer is exactly what the handler gave: the NUL that ends it is not kept.
    CHECK(status == "protocol=4\nstate=pc\n");
    waiting.join();
    CHECK(slow == "ok");
    server.stop();
    std::filesystem::remove_all(folder);
}
