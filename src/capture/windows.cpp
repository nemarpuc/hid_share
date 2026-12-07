// SPDX-License-Identifier: MIT
//
// The Windows backend. While the computer has the input, Raw Input (registered
// with RIDEV_INPUTSINK, so it arrives whatever window has the focus, a game
// included) only watches for shortcuts; nothing is hooked and nothing is slowed.
// While a device has it, low-level hooks swallow every event: the cursor stays
// where it was and the movement is read from where each swallowed move would
// have taken it. The hooks are installed afresh on every switch, so one that
// Windows removed (LowLevelHooksTimeout) is back the next time.
//
// Windows does not let a program see or block the input of a program that runs
// with higher rights (User Interface Privilege Isolation): for a game started as
// administrator, start hid_share as administrator too.
#include "capture.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <bitset>
#include <mutex>
#include <vector>

namespace hids {
namespace {

constexpr UINT task_message = WM_APP + 1;

// A PS/2 set-1 scan code to the Linux key code the key map takes. The plain
// codes are the same numbers; the E0-prefixed ones are listed.
unsigned linux_code(const unsigned scan, const bool extended, const unsigned vk) noexcept {
    // Pause shares scan code 0x45 with Num Lock.
    if (vk == VK_PAUSE)
        return 119;
    // Media keys go by their virtual key: laptop Fn keys and vendor keyboard
    // drivers often send them with no scan code at all.
    switch (vk) {
    case VK_VOLUME_MUTE:
        return 113;
    case VK_VOLUME_DOWN:
        return 114;
    case VK_VOLUME_UP:
        return 115;
    case VK_BROWSER_BACK:
        return 158;
    case VK_MEDIA_NEXT_TRACK:
        return 163;
    case VK_MEDIA_PLAY_PAUSE:
        return 164;
    case VK_MEDIA_PREV_TRACK:
        return 165;
    case VK_MEDIA_STOP:
        return 166;
    case VK_BROWSER_HOME:
        return 172;
    default:
        break;
    }
    if (!extended) {
        switch (scan) {
        case 0x70:
            return 93; // Katakana/Hiragana
        case 0x73:
            return 89; // Ro
        case 0x79:
            return 92; // Henkan
        case 0x7B:
            return 94; // Muhenkan
        case 0x7D:
            return 124; // Yen
        default:
            return scan <= 0x58 ? scan : 0;
        }
    }
    switch (scan) {
    case 0x1C:
        return 96; // keypad Enter
    case 0x1D:
        return 97; // right Ctrl
    case 0x35:
        return 98; // keypad /
    case 0x37:
        return 99; // Print Screen
    case 0x38:
        return 100; // right Alt
    case 0x45:
        return 69; // Num Lock
    case 0x47:
        return 102; // Home
    case 0x48:
        return 103; // Up
    case 0x49:
        return 104; // Page Up
    case 0x4B:
        return 105; // Left
    case 0x4D:
        return 106; // Right
    case 0x4F:
        return 107; // End
    case 0x50:
        return 108; // Down
    case 0x51:
        return 109; // Page Down
    case 0x52:
        return 110; // Insert
    case 0x53:
        return 111; // Delete
    case 0x5B:
        return 125; // left Windows
    case 0x5C:
        return 126; // right Windows
    case 0x5D:
        return 127; // Menu
    case 0x20:
        return 113; // Mute
    case 0x2E:
        return 114; // Volume Down
    case 0x30:
        return 115; // Volume Up
    case 0x19:
        return 163; // Next Track
    case 0x22:
        return 164; // Play/Pause
    case 0x10:
        return 165; // Previous Track
    case 0x24:
        return 166; // Stop
    default:
        return 0;
    }
}

class WindowsCapture final : public Capture {
  public:
    ~WindowsCapture() override {
        unhook();
        if (window_ != nullptr)
            DestroyWindow(window_);
        instance_ = nullptr;
    }

    const char* name() const noexcept override { return "windows"; }

    std::string start(CaptureHandler& handler) override {
        handler_ = &handler;
        instance_ = this;
        thread_ = GetCurrentThreadId();
        // The hooks run on this thread: it must never wait behind a game.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        // Make the thread's message queue exist before anyone posts to it.
        MSG message;
        PeekMessageA(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

        WNDCLASSA window_class{};
        window_class.lpfnWndProc = window_proc;
        window_class.hInstance = GetModuleHandleA(nullptr);
        window_class.lpszClassName = "hid_share_input";
        RegisterClassA(&window_class);
        window_ = CreateWindowExA(0, window_class.lpszClassName, "hid_share", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, nullptr, window_class.hInstance, nullptr);
        if (window_ == nullptr)
            return "the input window could not be created";
        RAWINPUTDEVICE devices[2]{};
        devices[0] = {0x01, 0x06, RIDEV_INPUTSINK, window_}; // keyboard
        devices[1] = {0x01, 0x02, RIDEV_INPUTSINK, window_}; // mouse
        if (!RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE)))
            return "Raw Input could not be registered";
        return {};
    }

    bool grab() override {
        if (grabbed_)
            return true;
        // A key or button held now was pressed on the computer: its release
        // goes to the computer too, or it would stay held there.
        pass_keys_ = held_keys_;
        pass_buttons_ = held_buttons_;
        // The cursor waits in the middle of the primary screen, so a move is
        // never cut short by a screen edge; it goes back where it was after.
        GetCursorPos(&before_);
        parked_ = {GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
        SetCursorPos(parked_.x, parked_.y);
        if (!hook()) {
            SetCursorPos(before_.x, before_.y);
            return false;
        }
        grabbed_ = true;
        return true;
    }

    void release() override {
        if (!grabbed_)
            return;
        grabbed_ = false;
        unhook();
        SetCursorPos(before_.x, before_.y);
    }

    void run() override {
        MSG message;
        while (GetMessageA(&message, nullptr, 0, 0) > 0) {
            if (message.message == task_message && message.hwnd == nullptr) {
                std::vector<std::function<void()>> tasks;
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    tasks.swap(tasks_);
                }
                for (const std::function<void()>& task : tasks)
                    task();
                continue;
            }
            TranslateMessage(&message);
            DispatchMessageA(&message);
        }
    }

    void stop() override { PostThreadMessageA(thread_, WM_QUIT, 0, 0); }

    void post(std::function<void()> task) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            tasks_.push_back(std::move(task));
        }
        PostThreadMessageA(thread_, task_message, 0, 0);
    }

  private:
    bool hook() {
        unhook();
        const HINSTANCE module = GetModuleHandleA(nullptr);
        mouse_hook_ = SetWindowsHookExA(WH_MOUSE_LL, mouse_proc, module, 0);
        keyboard_hook_ = SetWindowsHookExA(WH_KEYBOARD_LL, keyboard_proc, module, 0);
        if (mouse_hook_ != nullptr && keyboard_hook_ != nullptr)
            return true;
        unhook();
        return false;
    }

    void unhook() {
        if (mouse_hook_ != nullptr)
            UnhookWindowsHookEx(mouse_hook_);
        if (keyboard_hook_ != nullptr)
            UnhookWindowsHookEx(keyboard_hook_);
        mouse_hook_ = keyboard_hook_ = nullptr;
    }

    // The Japanese layout's mode keys: 半角/全角 (VK_OEM_AUTO, VK_OEM_ENLW, which
    // alternate), カタカナ/ひらがな (VK_OEM_COPY) and 英数 (VK_OEM_ATTN). Their
    // releases do not reliably come as pairs to their presses; with repeats
    // dropped, one lost release would leave the key held on the device for good.
    // Each press is sent as a whole tap instead, and releases are ignored:
    // holding a mode key does nothing anyway.
    static bool media_vk(const DWORD vk) noexcept {
        return vk == VK_BROWSER_BACK || vk == VK_BROWSER_HOME ||
               (vk >= VK_VOLUME_MUTE && vk <= VK_MEDIA_PLAY_PAUSE);
    }

    static bool ime_toggle(const DWORD vk) noexcept { return vk >= 0xF0 && vk <= 0xF4; }

    void tap(const unsigned code, const bool grabbed) {
        if (code == 0 || code >= held_keys_.size())
            return;
        held_keys_[code] = false;
        on_key_code(code, true, grabbed);
        on_key_code(code, false, grabbed);
    }

    // A key seen by Raw Input or a hook. Repeats are dropped: only changes count.
    void on_key_code(const unsigned code, const bool down, const bool grabbed) {
        if (code == 0 || code >= held_keys_.size() || held_keys_[code] == down)
            return;
        held_keys_[code] = down;
        HidKey key;
        if (evdev_to_hid(code, key))
            handler_->key(key, down, grabbed);
    }

    void on_button(const unsigned button, const bool down, const bool grabbed) {
        if (button == 0 || button >= held_buttons_.size() || held_buttons_[button] == down)
            return;
        if (!grabbed && grabbed_) {
            // As for keys: a release queued before the switch (the click on the
            // window's switch button), not a removed hook.
            if (!down && pass_buttons_[button])
                pass_buttons_[button] = false;
            else
                static_cast<void>(hook());
        }
        held_buttons_[button] = down;
        handler_->button(button, down, grabbed);
    }

    void on_raw(const HRAWINPUT handle) {
        RAWINPUT input{};
        UINT size = sizeof(input);
        if (GetRawInputData(handle, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) ==
            static_cast<UINT>(-1))
            return;
        // While a device has the input the hooks swallow every event before Raw
        // Input sees it, and report it themselves. An event that still arrives
        // here (other than a release let through to the computer, which the hook
        // has counted already) means Windows removed a hook that took too long
        // (LowLevelHooksTimeout): the hooks are put back, and the event is seen
        // as the computer's, so a shortcut still works.
        if (input.header.dwType == RIM_TYPEKEYBOARD) {
            const RAWKEYBOARD& key = input.data.keyboard;
            const bool down = (key.Flags & RI_KEY_BREAK) == 0;
            const unsigned code = linux_code(key.MakeCode, (key.Flags & RI_KEY_E0) != 0, key.VKey);
            if (ime_toggle(key.VKey)) {
                // While grabbed the hook has reported it already.
                if (down && !grabbed_)
                    tap(code, false);
                return;
            }
            if (grabbed_ && code != 0 && code < held_keys_.size() && held_keys_[code] != down) {
                // A release Windows queued before the switch: it reached the
                // computer already, so the hook must not let the next one through.
                if (!down && pass_keys_[code])
                    pass_keys_[code] = false;
                else
                    static_cast<void>(hook());
            }
            on_key_code(code, down, false);
        } else if (input.header.dwType == RIM_TYPEMOUSE) {
            const USHORT flags = input.data.mouse.usButtonFlags;
            // The RI_MOUSE_* constants are int; the flags are a USHORT.
            using Flags = std::pair<USHORT, USHORT>;
            static constexpr std::array<Flags, 5> pairs = {
                Flags{static_cast<USHORT>(RI_MOUSE_BUTTON_1_DOWN),
                      static_cast<USHORT>(RI_MOUSE_BUTTON_1_UP)},
                Flags{static_cast<USHORT>(RI_MOUSE_BUTTON_2_DOWN),
                      static_cast<USHORT>(RI_MOUSE_BUTTON_2_UP)},
                Flags{static_cast<USHORT>(RI_MOUSE_BUTTON_3_DOWN),
                      static_cast<USHORT>(RI_MOUSE_BUTTON_3_UP)},
                Flags{static_cast<USHORT>(RI_MOUSE_BUTTON_4_DOWN),
                      static_cast<USHORT>(RI_MOUSE_BUTTON_4_UP)},
                Flags{static_cast<USHORT>(RI_MOUSE_BUTTON_5_DOWN),
                      static_cast<USHORT>(RI_MOUSE_BUTTON_5_UP)}};
            // Raw Input numbers left, right, middle; HID does the same.
            for (size_t index = 0; index < pairs.size(); ++index) {
                if ((flags & pairs[index].first) != 0)
                    on_button(static_cast<unsigned>(index + 1), true, false);
                if ((flags & pairs[index].second) != 0)
                    on_button(static_cast<unsigned>(index + 1), false, false);
            }
        }
    }

    static LRESULT CALLBACK window_proc(const HWND window, const UINT message, const WPARAM wparam,
                                        const LPARAM lparam) {
        if (message == WM_INPUT && instance_ != nullptr)
            instance_->on_raw(reinterpret_cast<HRAWINPUT>(lparam));
        return DefWindowProcA(window, message, wparam, lparam);
    }

    // True when the event was taken and must not reach Windows.
    bool on_mouse(const WPARAM message, const MSLLHOOKSTRUCT& info) {
        if (!grabbed_)
            return false;
        // What another program injected (this one's SetCursorPos included) is
        // swallowed, never sent: the parked cursor stays put.
        if ((info.flags & (LLMHF_INJECTED | LLMHF_LOWER_IL_INJECTED)) != 0)
            return true;
        const auto press = [&](const unsigned button, const bool down) {
            if (button < pass_buttons_.size() && pass_buttons_[button]) {
                pass_buttons_[button] = false;
                // The release of a button held before the switch belongs to the computer.
                if (!down) {
                    held_buttons_[button] = false;
                    return false;
                }
                // A press: its release was missed, and this one is the device's.
            }
            on_button(button, down, true);
            return true;
        };
        switch (message) {
        case WM_MOUSEMOVE: {
            const int dx = info.pt.x - parked_.x;
            const int dy = info.pt.y - parked_.y;
            if (dx != 0 || dy != 0)
                handler_->motion(dx, dy);
            return true;
        }
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
            return press(1, message == WM_LBUTTONDOWN);
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
            return press(2, message == WM_RBUTTONDOWN);
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
            return press(3, message == WM_MBUTTONDOWN);
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP:
            return press(HIWORD(info.mouseData) == XBUTTON1 ? 4U : 5U, message == WM_XBUTTONDOWN);
        case WM_MOUSEWHEEL:
            handler_->scroll(static_cast<short>(HIWORD(info.mouseData)) / double{WHEEL_DELTA}, 0.0);
            return true;
        case WM_MOUSEHWHEEL:
            handler_->scroll(0.0, static_cast<short>(HIWORD(info.mouseData)) / double{WHEEL_DELTA});
            return true;
        default:
            return true;
        }
    }

    bool on_key(const WPARAM message, const KBDLLHOOKSTRUCT& info) {
        if (!grabbed_)
            return false;
        // What another program injected goes on to Windows, except media keys:
        // those drivers inject them, and they belong to the device too.
        if ((info.flags & LLKHF_INJECTED) != 0 && !media_vk(info.vkCode))
            return false;
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const unsigned code =
            linux_code(info.scanCode, (info.flags & LLKHF_EXTENDED) != 0, info.vkCode);
        if (ime_toggle(info.vkCode)) {
            if (down)
                tap(code, true);
            return true;
        }
        if (code < pass_keys_.size() && pass_keys_[code]) {
            pass_keys_[code] = false;
            if (!down) {
                held_keys_[code] = false;
                return false;
            }
        }
        on_key_code(code, down, true);
        return true;
    }

    static LRESULT CALLBACK mouse_proc(const int code, const WPARAM wparam, const LPARAM lparam) {
        if (code == HC_ACTION && instance_ != nullptr &&
            instance_->on_mouse(wparam, *reinterpret_cast<const MSLLHOOKSTRUCT*>(lparam)))
            return 1;
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    static LRESULT CALLBACK keyboard_proc(const int code, const WPARAM wparam,
                                          const LPARAM lparam) {
        if (code == HC_ACTION && instance_ != nullptr &&
            instance_->on_key(wparam, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam)))
            return 1;
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    static inline WindowsCapture* instance_ = nullptr;

    CaptureHandler* handler_{};
    DWORD thread_{};
    HWND window_{};
    HHOOK mouse_hook_{};
    HHOOK keyboard_hook_{};
    std::atomic<bool> grabbed_{};
    POINT parked_{};
    POINT before_{};
    std::bitset<256> held_keys_{};
    std::bitset<256> pass_keys_{};
    std::bitset<9> held_buttons_{};
    std::bitset<9> pass_buttons_{};
    std::mutex mutex_;
    std::vector<std::function<void()>> tasks_;
};

} // namespace

std::unique_ptr<Capture> make_windows_capture() { return std::make_unique<WindowsCapture>(); }

} // namespace hids
