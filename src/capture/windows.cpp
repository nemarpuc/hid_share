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
// Two-finger touchpad scrolling does not reach the hooks while the window under
// the cursor handles the touchpad itself (DirectManipulation). While a device
// has the input a small, all but invisible window of this thread therefore lies
// under the parked cursor; a wheel message that reaches it was not swallowed by
// a hook, and is the device's.
//
// Raw Input still sees what the hooks swallow, and may see it before the hook
// does, so while a device has the input only the hooks report. Raw Input then
// serves two things: a release Windows had queued before the switch (it went
// to the computer), and noticing a hook that Windows removed: an event the
// hooks did not see within a moment puts them back.
//
// Windows does not let a program see or block the input of a program that runs
// with higher rights (User Interface Privilege Isolation): for a game started as
// administrator, start hid_share as administrator too.
#include "capture.hpp"
#include "held.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <mutex>
#include <vector>

namespace hids {
namespace {

constexpr UINT task_message = WM_APP + 1;
constexpr UINT_PTR check_timer = 1;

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
        if (catcher_ != nullptr)
            DestroyWindow(catcher_);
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
        create_catcher();
        return {};
    }

    bool grab() override {
        if (grabbed_)
            return true;
        keys_.begin_grab();
        buttons_.begin_grab();
        grab_time_ = GetTickCount();
        // The cursor waits in the middle of the primary screen, so a move is
        // never cut short by a screen edge; it goes back where it was after.
        GetCursorPos(&before_);
        parked_ = {GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
        SetCursorPos(parked_.x, parked_.y);
        show_catcher();
        mouse_tick_ = key_tick_ = GetTickCount64();
        if (!hook()) {
            hide_catcher();
            SetCursorPos(before_.x, before_.y);
            return false;
        }
        grabbed_ = true;
        return true;
    }

    void release() override {
        if (!grabbed_)
            return;
        if (timer_) {
            KillTimer(window_, check_timer);
            timer_ = false;
        }
        grabbed_ = false;
        unhook();
        hide_catcher();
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
    // The new hooks go in before the old ones come out, so no event slips
    // through to the computer. The newest runs first and swallows.
    bool hook() {
        const HINSTANCE module = GetModuleHandleA(nullptr);
        const HHOOK mouse = SetWindowsHookExA(WH_MOUSE_LL, mouse_proc, module, 0);
        const HHOOK keyboard = SetWindowsHookExA(WH_KEYBOARD_LL, keyboard_proc, module, 0);
        if (mouse == nullptr || keyboard == nullptr) {
            if (mouse != nullptr)
                UnhookWindowsHookEx(mouse);
            if (keyboard != nullptr)
                UnhookWindowsHookEx(keyboard);
            return false;
        }
        unhook();
        mouse_hook_ = mouse;
        keyboard_hook_ = keyboard;
        return true;
    }

    void create_catcher() {
        WNDCLASSA catcher_class{};
        catcher_class.lpfnWndProc = window_proc;
        catcher_class.hInstance = GetModuleHandleA(nullptr);
        catcher_class.lpszClassName = "hid_share_catcher";
        catcher_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassA(&catcher_class);
        catcher_ =
            CreateWindowExA(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            catcher_class.lpszClassName, "hid_share", WS_POPUP, 0, 0, 0, 0, nullptr,
                            nullptr, catcher_class.hInstance, nullptr);
        // Alpha 0 would let input through to the window below.
        if (catcher_ != nullptr)
            SetLayeredWindowAttributes(catcher_, 0, 1, LWA_ALPHA);
    }

    void show_catcher() {
        constexpr int half = 16;
        if (catcher_ != nullptr)
            SetWindowPos(catcher_, HWND_TOPMOST, parked_.x - half, parked_.y - half, 2 * half,
                         2 * half, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    void hide_catcher() {
        if (catcher_ != nullptr)
            ShowWindow(catcher_, SW_HIDE);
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
        if (code == 0)
            return;
        keys_.forget(code);
        on_key_code(code, true, grabbed);
        on_key_code(code, false, grabbed);
    }

    // A key seen by Raw Input or a hook. Repeats are dropped: only changes count.
    void on_key_code(const unsigned code, const bool down, const bool grabbed) {
        if (!keys_.change(code, down))
            return;
        HidKey key;
        if (evdev_to_hid(code, key))
            handler_->key(key, down, grabbed);
    }

    void on_button(const unsigned button, const bool down, const bool grabbed) {
        if (!buttons_.change(button, down))
            return;
        handler_->button(button, down, grabbed);
    }

    // Raw Input saw an event while a device has the input. The hooks should see
    // it too, before or just after; if they have not within a moment, Windows
    // removed them, and they are put back.
    void noticed_raw(ULONGLONG& raw_tick) {
        raw_tick = GetTickCount64();
        if (!timer_)
            timer_ = SetTimer(window_, check_timer, 250, nullptr) != 0;
    }

    void check_hooks() {
        KillTimer(window_, check_timer);
        timer_ = false;
        // A hook that is there ran at about the same time as Raw Input saw the
        // event; the two times may differ by a clock tick or a little more.
        constexpr ULONGLONG slack = 100;
        if (grabbed_ &&
            (raw_mouse_tick_ > mouse_tick_ + slack || raw_key_tick_ > key_tick_ + slack))
            static_cast<void>(hook());
    }

    // Whether the WM_INPUT being handled was made before the input was taken.
    [[nodiscard]] bool before_grab() const {
        return static_cast<LONG>(static_cast<DWORD>(GetMessageTime()) - grab_time_) < 0;
    }

    void on_raw(const HRAWINPUT handle) {
        RAWINPUT input{};
        UINT size = sizeof(input);
        if (GetRawInputData(handle, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) ==
            static_cast<UINT>(-1))
            return;
        // While a device has the input the hooks report (see the top).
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
            if (grabbed_) {
                if (before_grab() && keys_.queued_release(code, down))
                    on_key_code(code, false, false);
                else
                    noticed_raw(raw_key_tick_);
                return;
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
                const auto button = static_cast<unsigned>(index + 1);
                if ((flags & pairs[index].first) != 0 && !grabbed_)
                    on_button(button, true, false);
                if ((flags & pairs[index].second) != 0) {
                    if (!grabbed_)
                        on_button(button, false, false);
                    else if (before_grab() && buttons_.queued_release(button, false))
                        on_button(button, false, false);
                }
            }
            if (grabbed_)
                noticed_raw(raw_mouse_tick_);
        }
    }

    static LRESULT CALLBACK window_proc(const HWND window, const UINT message, const WPARAM wparam,
                                        const LPARAM lparam) {
        if (message == WM_INPUT && instance_ != nullptr)
            instance_->on_raw(reinterpret_cast<HRAWINPUT>(lparam));
        if (message == WM_TIMER && wparam == check_timer && instance_ != nullptr) {
            instance_->check_hooks();
            return 0;
        }
        if (instance_ != nullptr && window == instance_->catcher_ && window != nullptr) {
            if (message == WM_MOUSEACTIVATE)
                return MA_NOACTIVATE;
            if ((message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) && instance_->grabbed_) {
                instance_->on_wheel(message, GET_WHEEL_DELTA_WPARAM(wparam));
                return 0;
            }
        }
        return DefWindowProcA(window, message, wparam, lparam);
    }

    void on_wheel(const WPARAM message, const int delta) {
        const double notches = delta / double{WHEEL_DELTA};
        if (message == WM_MOUSEWHEEL)
            handler_->scroll(notches, 0.0);
        else
            handler_->scroll(0.0, notches);
    }

    // True when the event was taken and must not reach Windows.
    bool on_mouse(const WPARAM message, const MSLLHOOKSTRUCT& info) {
        if (!grabbed_)
            return false;
        // A move another program injected is swallowed and not sent: the parked
        // cursor stays put. Its clicks and wheel are the device's, as mouse
        // software (button remapping) sends them that way, unless a program
        // with lower rights than this one made them: those are only swallowed.
        if ((info.flags & LLMHF_LOWER_IL_INJECTED) != 0)
            return true;
        const bool injected = (info.flags & LLMHF_INJECTED) != 0;
        const auto press = [&](const unsigned button, const bool down) {
            // The release of a button pressed before the switch: the computer's.
            if (buttons_.computer_release(button, down)) {
                on_button(button, false, false);
                return false;
            }
            on_button(button, down, true);
            return true;
        };
        switch (message) {
        case WM_MOUSEMOVE: {
            if (injected)
                return true;
            // pt is where this move would take the cursor from where it is now,
            // which is not the parked point if something else moved it: put it
            // back, or every later move would carry the difference.
            POINT at = parked_;
            GetCursorPos(&at);
            const int dx = info.pt.x - at.x;
            const int dy = info.pt.y - at.y;
            if (dx != 0 || dy != 0)
                handler_->motion(dx, dy);
            if (at.x != parked_.x || at.y != parked_.y)
                SetCursorPos(parked_.x, parked_.y);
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
        case WM_MOUSEHWHEEL:
            on_wheel(message, GET_WHEEL_DELTA_WPARAM(info.mouseData));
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
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const unsigned code =
            linux_code(info.scanCode, (info.flags & LLKHF_EXTENDED) != 0, info.vkCode);
        if ((info.flags & LLKHF_INJECTED) != 0 && !media_vk(info.vkCode)) {
            // Seen as the computer's, as when the computer has the input.
            if (!ime_toggle(info.vkCode))
                on_key_code(code, down, false);
            return false;
        }
        if (ime_toggle(info.vkCode)) {
            if (down)
                tap(code, true);
            return true;
        }
        if (keys_.computer_release(code, down)) {
            on_key_code(code, false, false);
            return false;
        }
        on_key_code(code, down, true);
        return true;
    }

    static LRESULT CALLBACK mouse_proc(const int code, const WPARAM wparam, const LPARAM lparam) {
        if (code == HC_ACTION && instance_ != nullptr)
            instance_->mouse_tick_ = GetTickCount64();
        if (code == HC_ACTION && instance_ != nullptr &&
            instance_->on_mouse(wparam, *reinterpret_cast<const MSLLHOOKSTRUCT*>(lparam)))
            return 1;
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    static LRESULT CALLBACK keyboard_proc(const int code, const WPARAM wparam,
                                          const LPARAM lparam) {
        if (code == HC_ACTION && instance_ != nullptr)
            instance_->key_tick_ = GetTickCount64();
        if (code == HC_ACTION && instance_ != nullptr &&
            instance_->on_key(wparam, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam)))
            return 1;
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    static inline WindowsCapture* instance_ = nullptr;

    CaptureHandler* handler_{};
    DWORD thread_{};
    HWND window_{};
    HWND catcher_{};
    HHOOK mouse_hook_{};
    HHOOK keyboard_hook_{};
    std::atomic<bool> grabbed_{};
    POINT parked_{};
    POINT before_{};
    Held<256> keys_;
    Held<9> buttons_;
    // When the input was taken (GetTickCount), and the hook check's state.
    DWORD grab_time_{};
    ULONGLONG mouse_tick_{};
    ULONGLONG key_tick_{};
    ULONGLONG raw_mouse_tick_{};
    ULONGLONG raw_key_tick_{};
    bool timer_{};
    std::mutex mutex_;
    std::vector<std::function<void()>> tasks_;
};

} // namespace

std::unique_ptr<Capture> make_windows_capture() { return std::make_unique<WindowsCapture>(); }

} // namespace hids
