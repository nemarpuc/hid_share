// SPDX-License-Identifier: MIT
//
// A StatusNotifierItem (freedesktop.org's tray protocol, which KDE, most other
// desktops, and GNOME with the AppIndicator extension show) over sd-bus.
// Activating it opens the window; its context menu request does the same,
// and the window has the button that stops the daemon.
#include "tray.hpp"

#ifdef HID_SHARE_HAVE_SD_BUS

#include <systemd/sd-bus.h>
#include <unistd.h>

#include <atomic>
#include <cstring>

namespace hids {
namespace {

constexpr const char* item_path = "/StatusNotifierItem";
constexpr const char* item_interface = "org.kde.StatusNotifierItem";
constexpr const char* watcher_name = "org.kde.StatusNotifierWatcher";
constexpr int icon_size = 32;

std::atomic<bool> g_stop{false};
const TrayActions* g_actions = nullptr;
std::string g_service;

int read_string(sd_bus* /*bus*/, const char* /*path*/, const char* /*interface*/,
                const char* property, sd_bus_message* reply, void* /*data*/,
                sd_bus_error* /*error*/) {
    const char* text = "";
    if (std::strcmp(property, "Category") == 0)
        text = "ApplicationStatus";
    else if (std::strcmp(property, "Id") == 0 || std::strcmp(property, "Title") == 0)
        text = "hid_share";
    else if (std::strcmp(property, "Status") == 0)
        text = "Active";
    return sd_bus_message_append(reply, "s", text);
}

int read_false(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*,
               sd_bus_error*) {
    return sd_bus_message_append(reply, "b", 0);
}

int read_menu(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*,
              sd_bus_error*) {
    return sd_bus_message_append(reply, "o", "/NO_DBUSMENU");
}

// a(iiay): one image, ARGB32 in network byte order.
int append_pixmap(sd_bus_message* reply) {
    const std::vector<uint32_t> pixels = tray_icon_pixels(icon_size);
    std::vector<uint8_t> bytes;
    bytes.reserve(pixels.size() * 4);
    for (const uint32_t pixel : pixels) {
        bytes.push_back(static_cast<uint8_t>(pixel >> 24));
        bytes.push_back(static_cast<uint8_t>(pixel >> 16));
        bytes.push_back(static_cast<uint8_t>(pixel >> 8));
        bytes.push_back(static_cast<uint8_t>(pixel));
    }
    int result = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (result < 0)
        return result;
    result = sd_bus_message_open_container(reply, 'r', "iiay");
    if (result < 0)
        return result;
    result = sd_bus_message_append(reply, "ii", icon_size, icon_size);
    if (result < 0)
        return result;
    result = sd_bus_message_append_array(reply, 'y', bytes.data(), bytes.size());
    if (result < 0)
        return result;
    result = sd_bus_message_close_container(reply);
    if (result < 0)
        return result;
    return sd_bus_message_close_container(reply);
}

int read_pixmap(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*,
                sd_bus_error*) {
    return append_pixmap(reply);
}

// (sa(iiay)ss): icon name, icon, title, text.
int read_tooltip(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*,
                 sd_bus_error*) {
    int result = sd_bus_message_open_container(reply, 'r', "sa(iiay)ss");
    if (result < 0)
        return result;
    result = sd_bus_message_append(reply, "s", "");
    if (result < 0)
        return result;
    result = append_pixmap(reply);
    if (result < 0)
        return result;
    result = sd_bus_message_append(reply, "ss", "hid_share", "Click to open the window");
    if (result < 0)
        return result;
    return sd_bus_message_close_container(reply);
}

int read_empty_pixmap(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*,
                      sd_bus_error*) {
    int result = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (result < 0)
        return result;
    return sd_bus_message_close_container(reply);
}

int read_empty_string(sd_bus*, const char*, const char*, const char*, sd_bus_message* reply, void*,
                      sd_bus_error*) {
    return sd_bus_message_append(reply, "s", "");
}

int activate(sd_bus_message* message, void*, sd_bus_error*) {
    if (g_actions->open)
        g_actions->open();
    return sd_bus_reply_method_return(message, "");
}

int ignore(sd_bus_message* message, void*, sd_bus_error*) {
    return sd_bus_reply_method_return(message, "");
}

const sd_bus_vtable item_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Category", "s", read_string, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id", "s", read_string, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title", "s", read_string, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", read_string, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconName", "s", read_empty_string, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", read_pixmap, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconName", "s", read_empty_string, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconPixmap", "a(iiay)", read_empty_pixmap, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconName", "s", read_empty_string, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", read_empty_pixmap, 0,
                    SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", read_tooltip, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ItemIsMenu", "b", read_false, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", read_menu, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("Activate", "ii", "", activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ContextMenu", "ii", "", activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Scroll", "is", "", ignore, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END};

bool register_item(sd_bus* bus) {
    sd_bus_error error{};
    const int result =
        sd_bus_call_method(bus, watcher_name, "/StatusNotifierWatcher", watcher_name,
                           "RegisterStatusNotifierItem", &error, nullptr, "s", g_service.c_str());
    sd_bus_error_free(&error);
    return result >= 0;
}

// A tray host that starts (or starts again) gets the item.
int watcher_changed(sd_bus_message* message, void* data, sd_bus_error*) {
    const char* name = nullptr;
    const char* old_owner = nullptr;
    const char* new_owner = nullptr;
    if (sd_bus_message_read(message, "sss", &name, &old_owner, &new_owner) >= 0 &&
        name != nullptr && std::strcmp(name, watcher_name) == 0 && new_owner != nullptr &&
        new_owner[0] != '\0')
        register_item(static_cast<sd_bus*>(data));
    return 0;
}

} // namespace

bool run_tray(const TrayActions& actions, std::string& why) {
    g_actions = &actions;
    sd_bus* bus = nullptr;
    if (sd_bus_open_user(&bus) < 0) {
        why = "no session bus";
        return false;
    }
    g_service = "org.kde.StatusNotifierItem-" + std::to_string(getpid()) + "-1";
    sd_bus_slot* object = nullptr;
    sd_bus_slot* match = nullptr;
    if (sd_bus_add_object_vtable(bus, &object, item_path, item_interface, item_vtable, nullptr) <
            0 ||
        sd_bus_request_name(bus, g_service.c_str(), 0) < 0) {
        why = "the tray item could not be published";
        sd_bus_slot_unref(object);
        sd_bus_flush_close_unref(bus);
        return false;
    }
    sd_bus_match_signal(bus, &match, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                        "org.freedesktop.DBus", "NameOwnerChanged", watcher_changed, bus);
    // No tray host yet is no failure: one that starts later gets the item.
    if (!register_item(bus))
        why = "no tray host is running (on GNOME, the AppIndicator extension shows it)";
    while (!g_stop.load()) {
        int result = 0;
        do {
            result = sd_bus_process(bus, nullptr);
        } while (result > 0);
        if (result < 0)
            break;
        sd_bus_wait(bus, 200000); // 0.2 s, so a stop is seen soon
    }
    sd_bus_slot_unref(match);
    sd_bus_slot_unref(object);
    sd_bus_flush_close_unref(bus);
    return true;
}

void stop_tray() { g_stop.store(true); }

} // namespace hids

#else

namespace hids {

bool run_tray(const TrayActions&, std::string& why) {
    why = "built without sd-bus (libsystemd), so there is no tray icon";
    return false;
}

void stop_tray() {}

} // namespace hids

#endif
