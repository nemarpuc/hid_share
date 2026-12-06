// SPDX-License-Identifier: MIT
//
// The macOS backend: one event tap sees every key, whatever app has the focus.
// While a device has the input it drops every event and reads the movement from
// the events' own deltas, with the cursor detached and hidden. The tap needs the
// Accessibility permission. Secure Input (a password field) hides keys from
// every tap, this one included.
#include "capture.hpp"

#include <ApplicationServices/ApplicationServices.h>
// Volume, playback and brightness keys arrive as system-defined events, read
// through NSEvent (this file is built as Objective-C++).
#import <AppKit/AppKit.h>
#include <IOKit/hidsystem/ev_keymap.h>

#include <bitset>
#include <mutex>
#include <vector>

namespace hids {
namespace {

// A macOS virtual key code to its Keyboard-page usage; 0 where there is none.
constexpr uint8_t usages[128] = {
    0x04, 0x16, 0x07, 0x09, 0x0B, 0x0A, 0x1D, 0x1B, // A S D F H G Z X
    0x06, 0x19, 0x64, 0x05, 0x14, 0x1A, 0x08, 0x15, // C V ISO B Q W E R
    0x1C, 0x17, 0x1E, 0x1F, 0x20, 0x21, 0x23, 0x22, // Y T 1 2 3 4 6 5
    0x2E, 0x26, 0x24, 0x2D, 0x25, 0x27, 0x30, 0x12, // = 9 7 - 8 0 ] O
    0x18, 0x2F, 0x0C, 0x13, 0x28, 0x0F, 0x0D, 0x34, // U [ I P Return L J '
    0x0E, 0x33, 0x31, 0x36, 0x38, 0x11, 0x10, 0x37, // K ; Backslash , / N M .
    0x2B, 0x2C, 0x35, 0x2A, 0x00, 0x29, 0xE7, 0xE3, // Tab Space ` Backspace - Esc RCmd Cmd
    0xE1, 0x39, 0xE2, 0xE0, 0xE5, 0xE6, 0xE4, 0x00, // Shift Caps Opt Ctrl RShift ROpt RCtrl -
    0x6C, 0x63, 0x00, 0x55, 0x00, 0x57, 0x00, 0x53, // F17 KP. - KP* - KP+ - Clear
    0x00, 0x00, 0x00, 0x54, 0x58, 0x00, 0x56, 0x6D, // - - - KP/ KPEnter - KP- F18
    0x6E, 0x67, 0x62, 0x59, 0x5A, 0x5B, 0x5C, 0x5D, // F19 KP= KP0 KP1 KP2 KP3 KP4 KP5
    0x5E, 0x5F, 0x6F, 0x60, 0x61, 0x89, 0x87, 0x85, // KP6 KP7 F20 KP8 KP9 Yen Ro KP,
    0x3E, 0x3F, 0x40, 0x3C, 0x41, 0x42, 0x91, 0x44, // F5 F6 F7 F3 F8 F9 Eisu F11
    0x90, 0x68, 0x6B, 0x69, 0x00, 0x43, 0x00, 0x45, // Kana F13 F16 F14 - F10 - F12
    0x00, 0x6A, 0x49, 0x4A, 0x4B, 0x4C, 0x3D, 0x4D, // - F15 Help Home PgUp Del F4 End
    0x3B, 0x4E, 0x3A, 0x50, 0x4F, 0x51, 0x52, 0x00, // F2 PgDn F1 Left Right Down Up -
};

constexpr const char* denied_text =
    "no permission to watch the keyboard: turn hid_share_daemon on under System Settings > "
    "Privacy & Security > Accessibility (and Input Monitoring, where it is listed)";

// NX_SYSDEFINED (IOKit/hidsystem/IOLLEvent.h), the event type of the media
// keys, and the subtype of their events.
constexpr CGEventType system_defined = static_cast<CGEventType>(14);
constexpr short aux_control_buttons = 8;

// A media key (NX_KEYTYPE_*) to its Consumer page usage; 0 when it has none.
uint16_t media_usage(const int key) noexcept {
    switch (key) {
    case NX_KEYTYPE_SOUND_UP:
        return 0x00E9;
    case NX_KEYTYPE_SOUND_DOWN:
        return 0x00EA;
    case NX_KEYTYPE_MUTE:
        return 0x00E2;
    case NX_KEYTYPE_PLAY:
        return 0x00CD;
    case NX_KEYTYPE_NEXT:
    case NX_KEYTYPE_FAST:
        return 0x00B5;
    case NX_KEYTYPE_PREVIOUS:
    case NX_KEYTYPE_REWIND:
        return 0x00B6;
    case NX_KEYTYPE_BRIGHTNESS_UP:
        return 0x006F;
    case NX_KEYTYPE_BRIGHTNESS_DOWN:
        return 0x0070;
    default:
        return 0;
    }
}

class MacCapture final : public Capture {
  public:
    ~MacCapture() override {
        if (grabbed_)
            release();
        if (tap_ != nullptr) {
            CGEventTapEnable(tap_, false);
            CFRelease(tap_);
        }
        if (tap_source_ != nullptr)
            CFRelease(tap_source_);
        if (task_source_ != nullptr)
            CFRelease(task_source_);
    }

    const char* name() const noexcept override { return "macos"; }

    std::string start(CaptureHandler& handler) override {
        handler_ = &handler;
        const CGEventMask mask =
            CGEventMaskBit(kCGEventMouseMoved) | CGEventMaskBit(kCGEventLeftMouseDragged) |
            CGEventMaskBit(kCGEventRightMouseDragged) | CGEventMaskBit(kCGEventOtherMouseDragged) |
            CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventLeftMouseUp) |
            CGEventMaskBit(kCGEventRightMouseDown) | CGEventMaskBit(kCGEventRightMouseUp) |
            CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventOtherMouseUp) |
            CGEventMaskBit(kCGEventScrollWheel) | CGEventMaskBit(kCGEventKeyDown) |
            CGEventMaskBit(kCGEventKeyUp) | CGEventMaskBit(kCGEventFlagsChanged) |
            CGEventMaskBit(system_defined);
        tap_ = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault,
                                mask, on_event, this);
        if (tap_ == nullptr) {
            // Shows the system's own dialog that leads to the setting, once per
            // run: start() is tried again every few seconds until it is given.
            static bool asked = false;
            if (asked)
                return denied_text;
            asked = true;
            const void* keys[] = {kAXTrustedCheckOptionPrompt};
            const void* values[] = {kCFBooleanTrue};
            CFDictionaryRef options = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1,
                                                         &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
            static_cast<void>(AXIsProcessTrustedWithOptions(options));
            CFRelease(options);
            return denied_text;
        }
        loop_ = CFRunLoopGetCurrent();
        tap_source_ = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap_, 0);
        CFRunLoopAddSource(loop_, tap_source_, kCFRunLoopCommonModes);

        CFRunLoopSourceContext context{};
        context.info = this;
        context.perform = on_tasks;
        task_source_ = CFRunLoopSourceCreate(kCFAllocatorDefault, 0, &context);
        CFRunLoopAddSource(loop_, task_source_, kCFRunLoopCommonModes);
        return {};
    }

    bool grab() override {
        if (!grabbed_) {
            // What is held now was pressed on the computer; its release goes there.
            pass_keys_ = held_keys_;
            pass_buttons_ = held_buttons_;
            pass_media_ = held_media_;
            grabbed_ = true;
            // Movement no longer moves the cursor; the events still carry it.
            CGAssociateMouseAndMouseCursorPosition(false);
            CGDisplayHideCursor(kCGDirectMainDisplay);
        }
        return true;
    }

    void release() override {
        if (!grabbed_)
            return;
        grabbed_ = false;
        CGAssociateMouseAndMouseCursorPosition(true);
        CGDisplayShowCursor(kCGDirectMainDisplay);
    }

    void run() override { CFRunLoopRun(); }

    void stop() override {
        post([this] { CFRunLoopStop(loop_); });
    }

    void post(std::function<void()> task) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            tasks_.push_back(std::move(task));
        }
        CFRunLoopSourceSignal(task_source_);
        CFRunLoopWakeUp(loop_);
    }

  private:
    static void on_tasks(void* info) {
        auto* self = static_cast<MacCapture*>(info);
        std::vector<std::function<void()>> tasks;
        {
            const std::lock_guard<std::mutex> lock(self->mutex_);
            tasks.swap(self->tasks_);
        }
        for (const std::function<void()>& task : tasks)
            task();
    }

    static CGEventRef on_event(CGEventTapProxy, const CGEventType type, const CGEventRef event,
                               void* info) {
        return static_cast<MacCapture*>(info)->handle(type, event);
    }

    // A button press or release. False: let it through to the computer.
    bool press(const unsigned button, const bool down) {
        if (button >= held_buttons_.size())
            return grabbed_;
        if (!down && pass_buttons_[button]) {
            pass_buttons_[button] = false;
            held_buttons_[button] = false;
            return false;
        }
        held_buttons_[button] = down;
        handler_->button(button, down, grabbed_);
        return grabbed_;
    }

    // Returning null drops the event.
    CGEventRef handle(const CGEventType type, const CGEventRef event) {
        if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
            // The system switches a slow tap off; it is switched straight back on.
            CGEventTapEnable(tap_, true);
            return event;
        }
        if (type == system_defined)
            return media(event);
        // Only what the hardware produced counts. An event another program
        // posted goes on to the system untouched.
        if (CGEventGetIntegerValueField(event, kCGEventSourceStateID) !=
            kCGEventSourceStateHIDSystemState)
            return event;
        bool take = grabbed_;
        switch (type) {
        case kCGEventMouseMoved:
        case kCGEventLeftMouseDragged:
        case kCGEventRightMouseDragged:
        case kCGEventOtherMouseDragged:
            if (grabbed_) {
                const double dx = CGEventGetDoubleValueField(event, kCGMouseEventDeltaX);
                const double dy = CGEventGetDoubleValueField(event, kCGMouseEventDeltaY);
                if (dx != 0.0 || dy != 0.0)
                    handler_->motion(dx, dy);
            }
            break;
        case kCGEventLeftMouseDown:
        case kCGEventLeftMouseUp:
            take = press(1, type == kCGEventLeftMouseDown);
            break;
        case kCGEventRightMouseDown:
        case kCGEventRightMouseUp:
            take = press(2, type == kCGEventRightMouseDown);
            break;
        case kCGEventOtherMouseDown:
        case kCGEventOtherMouseUp: {
            // Button number 2 is the middle one; the rest follow in order.
            const int64_t number = CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber);
            take = press(static_cast<unsigned>(number + 1), type == kCGEventOtherMouseDown);
            break;
        }
        case kCGEventScrollWheel:
            if (grabbed_) {
                // In lines; up and left are positive.
                handler_->scroll(CGEventGetDoubleValueField(event, kCGScrollWheelEventDeltaAxis1),
                                 -CGEventGetDoubleValueField(event, kCGScrollWheelEventDeltaAxis2));
            }
            break;
        case kCGEventKeyDown:
        case kCGEventKeyUp:
        case kCGEventFlagsChanged: {
            const int64_t code = CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
            if (code < 0 || code >= 128 || usages[code] == 0)
                break;
            const auto index = static_cast<size_t>(code);
            // A modifier reports only that it changed.
            const bool down =
                type == kCGEventFlagsChanged ? !held_keys_[index] : type == kCGEventKeyDown;
            if (!down && pass_keys_[index]) {
                pass_keys_[index] = false;
                held_keys_[index] = false;
                take = false;
                break;
            }
            // A held key repeats; only changes count.
            if (held_keys_[index] == down)
                break;
            held_keys_[index] = down;
            handler_->key({usages[code], false}, down, grabbed_);
            break;
        }
        default:
            break;
        }
        return take ? nullptr : event;
    }

    // A media key event; null when it was taken.
    CGEventRef media(const CGEventRef event) {
        int key = -1;
        bool down = false;
        @autoreleasepool {
            NSEvent* ns = [NSEvent eventWithCGEvent:event];
            if (ns == nil || ns.subtype != aux_control_buttons)
                return event;
            const NSInteger data = ns.data1;
            key = static_cast<int>((data & 0xFFFF0000) >> 16);
            // 0xA: pressed, 0xB: released.
            down = ((data & 0xFF00) >> 8) == 0xA;
        }
        const uint16_t usage = media_usage(key);
        if (usage == 0 || key < 0 || static_cast<size_t>(key) >= held_media_.size())
            return grabbed_ ? nullptr : event;
        const auto index = static_cast<size_t>(key);
        // Pressed on the computer before the switch: its release goes there too.
        if (!down && pass_media_[index]) {
            pass_media_[index] = false;
            held_media_[index] = false;
            return event;
        }
        // A held media key repeats; only changes count.
        if (held_media_[index] != down) {
            held_media_[index] = down;
            handler_->key({usage, true}, down, grabbed_);
        }
        return grabbed_ ? nullptr : event;
    }

    CaptureHandler* handler_{};
    CFMachPortRef tap_{};
    CFRunLoopSourceRef tap_source_{};
    CFRunLoopSourceRef task_source_{};
    CFRunLoopRef loop_{};
    bool grabbed_{};
    std::bitset<128> held_keys_{};
    std::bitset<128> pass_keys_{};
    std::bitset<33> held_buttons_{};
    std::bitset<33> pass_buttons_{};
    std::bitset<32> held_media_{};
    std::bitset<32> pass_media_{};
    std::mutex mutex_;
    std::vector<std::function<void()>> tasks_;
};

} // namespace

std::unique_ptr<Capture> make_macos_capture() { return std::make_unique<MacCapture>(); }

} // namespace hids
