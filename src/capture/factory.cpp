// SPDX-License-Identifier: MIT
#include "capture.hpp"

namespace hids {

#if defined(_WIN32)
std::unique_ptr<Capture> make_windows_capture();
std::unique_ptr<Capture> make_capture() { return make_windows_capture(); }
#elif defined(__APPLE__)
std::unique_ptr<Capture> make_macos_capture();
std::unique_ptr<Capture> make_capture() { return make_macos_capture(); }
#else
std::unique_ptr<Capture> make_evdev_capture();
std::unique_ptr<Capture> make_capture() { return make_evdev_capture(); }
#endif

} // namespace hids
