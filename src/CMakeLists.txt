add_library(hid_share_core STATIC
  core/config.cpp
  core/ini_edit.cpp
  core/keymap.cpp
)
target_include_directories(hid_share_core PUBLIC "${PROJECT_SOURCE_DIR}/include")
hid_share_warnings(hid_share_core)

add_library(hid_share_output STATIC
  output/adb.cpp
  output/process.cpp
  output/aoa_port.cpp
  output/hub.cpp
  output/mim_port.cpp
)
target_include_directories(hid_share_output PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/output")
target_link_libraries(hid_share_output PUBLIC hid_share_core hid_share_proxy
                                                 aoahid::aoahid mimusb::mimusb Threads::Threads)
hid_share_warnings(hid_share_output)

# --- Input capture: one backend per system ---

add_library(hid_share_capture STATIC capture/factory.cpp)
target_include_directories(hid_share_capture PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/capture")
target_link_libraries(hid_share_capture PUBLIC hid_share_core Threads::Threads)
hid_share_warnings(hid_share_capture)
if(WIN32)
  target_sources(hid_share_capture PRIVATE capture/windows.cpp)
  target_link_libraries(hid_share_capture PRIVATE user32)
elseif(APPLE)
  target_sources(hid_share_capture PRIVATE capture/macos.cpp)
  # Objective-C++ for NSEvent, which reads the media keys' events.
  set_source_files_properties(capture/macos.cpp PROPERTIES COMPILE_OPTIONS "-xobjective-c++")
  target_link_libraries(hid_share_capture PRIVATE "-framework ApplicationServices"
                                                     "-framework CoreFoundation"
                                                     "-framework AppKit")
else()
  # evdev needs only the kernel headers.
  target_sources(hid_share_capture PRIVATE capture/evdev.cpp)
endif()

# --- Control endpoint, shared by the daemon and its clients ---

add_library(hid_share_control STATIC daemon/control.cpp daemon/paths.cpp daemon/store.cpp)
target_include_directories(hid_share_control PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/daemon")
target_link_libraries(hid_share_control PUBLIC hid_share_core Threads::Threads)
if(WIN32)
  target_link_libraries(hid_share_control PRIVATE advapi32)
endif()
hid_share_warnings(hid_share_control)

add_library(hid_share_daemon_lib STATIC daemon/daemon.cpp daemon/usb_watch.cpp
                                        daemon/autostart.cpp)
target_link_libraries(hid_share_daemon_lib PUBLIC hid_share_control hid_share_capture
                                                     hid_share_output)
hid_share_warnings(hid_share_daemon_lib)
if(WIN32)
  # SHGetKnownFolderPath and CoTaskMemFree (the Program Files check of autostart.cpp).
  target_link_libraries(hid_share_daemon_lib PRIVATE shell32 ole32)
endif()

# The daemon's tray icon (src/tray/tray.hpp).
add_library(hid_share_tray STATIC tray/icon.cpp)
target_include_directories(hid_share_tray PUBLIC tray)
target_compile_features(hid_share_tray PUBLIC cxx_std_20)
if(WIN32)
  target_sources(hid_share_tray PRIVATE tray/windows.cpp)
  target_link_libraries(hid_share_tray PRIVATE user32 gdi32 shell32)
elseif(APPLE)
  target_sources(hid_share_tray PRIVATE tray/macos.mm)
  target_link_libraries(hid_share_tray PRIVATE "-framework AppKit")
else()
  target_sources(hid_share_tray PRIVATE tray/linux.cpp)
  # The StatusNotifierItem speaks D-Bus through sd-bus; without libsystemd the
  # daemon simply has no tray icon.
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(HID_SHARE_SYSTEMD IMPORTED_TARGET libsystemd)
  endif()
  if(HID_SHARE_SYSTEMD_FOUND)
    target_compile_definitions(hid_share_tray PRIVATE HID_SHARE_HAVE_SD_BUS)
    target_link_libraries(hid_share_tray PRIVATE PkgConfig::HID_SHARE_SYSTEMD)
  else()
    message(STATUS "libsystemd not found: the daemon is built without a tray icon")
  endif()
endif()
hid_share_warnings(hid_share_tray)

# aoahid_adb_proxy v0.1.0 (MIT), vendored unmodified from
# github.com/nemarpuc/aoahid_adb_proxy at bff5aaa. It needs libaoahid 0.2. It is built
# apart from the rest so the project's warning flags do not apply to it.
add_library(hid_share_proxy STATIC
  "${PROJECT_SOURCE_DIR}/third_party/aoahid_adb_proxy/aoahid_adb_proxy.cpp")
target_include_directories(hid_share_proxy PUBLIC
  "${PROJECT_SOURCE_DIR}/third_party/aoahid_adb_proxy")
target_link_libraries(hid_share_proxy PUBLIC aoahid::aoahid Threads::Threads)
if(WIN32)
  target_link_libraries(hid_share_proxy PRIVATE ws2_32)
endif()
