// SPDX-License-Identifier: MIT
#pragma once

#include "hid_share/keymap.hpp"

#include <functional>
#include <memory>
#include <string>

namespace hids {

// Called by a Capture on its own thread. `grabbed` says whether the event was
// taken from the computer (it then goes to the device) or only seen (the
// computer has it too: only shortcuts look at it).
class CaptureHandler {
  public:
    virtual ~CaptureHandler() = default;
    virtual void motion(double dx, double dy) = 0;
    // In wheel notches; positive wheel scrolls up, positive pan right.
    virtual void scroll(double wheel, double pan) = 0;
    virtual void button(unsigned button, bool down, bool grabbed) = 0;
    virtual void key(HidKey key, bool down, bool grabbed) = 0;
    // The system ended the grab on its own.
    virtual void lost() = 0;
};

// One way of seeing every key, and of taking the keyboard and mouse from the
// computer on request. Everything except stop() and post() is called on the
// thread that calls run().
class Capture {
  public:
    virtual ~Capture() = default;
    [[nodiscard]] virtual const char* name() const noexcept = 0;
    // Empty on success, else what is missing (a permission, with how to give it).
    [[nodiscard]] virtual std::string start(CaptureHandler& handler) = 0;
    // Takes the keyboard and mouse. False when the system refused.
    [[nodiscard]] virtual bool grab() = 0;
    // Gives them back; the cursor is where it was before grab().
    virtual void release() = 0;
    // Runs the event loop until stop().
    virtual void run() = 0;
    virtual void stop() = 0;
    // Runs a function on the event loop's thread.
    virtual void post(std::function<void()> task) = 0;
};

// The backend of this system: evdev on Linux (X11, Wayland and the console
// alike), low-level hooks and Raw Input on Windows, an event tap on macOS.
[[nodiscard]] std::unique_ptr<Capture> make_capture();

} // namespace hids
