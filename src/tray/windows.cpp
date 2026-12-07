// SPDX-License-Identifier: MIT
//
// The notification area icon (Shell_NotifyIconW). Left click opens the window;
// right click shows a menu that opens it or stops the daemon.
#include "tray.hpp"

#include <windows.h>
// After windows.h, which it needs.
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <vector>

namespace hids {
namespace {

constexpr UINT tray_message = WM_APP + 1;
constexpr UINT stop_message = WM_APP + 2;
constexpr UINT open_command = 1;
constexpr UINT quit_command = 2;

const TrayActions* g_actions = nullptr;
std::atomic<HWND> g_window{nullptr};
std::atomic<bool> g_stop{false};
UINT g_taskbar_created = 0;
HICON g_icon = nullptr;

HICON make_icon() {
    const int size = GetSystemMetrics(SM_CXSMICON) >= 20 ? 32 : 16;
    const std::vector<uint32_t> pixels = tray_icon_pixels(size);
    BITMAPV5HEADER header{};
    header.bV5Size = sizeof header;
    header.bV5Width = size;
    header.bV5Height = -size; // rows from the top
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask = 0x00FF0000;
    header.bV5GreenMask = 0x0000FF00;
    header.bV5BlueMask = 0x000000FF;
    header.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    const HDC screen = GetDC(nullptr);
    const HBITMAP colour = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&header),
                                            DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (colour == nullptr)
        return LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
    std::copy(pixels.begin(), pixels.end(), static_cast<uint32_t*>(bits));
    // The mask is all zeros: the alpha channel says what shows.
    const std::vector<uint8_t> zeros(static_cast<size_t>((size + 15) / 16 * 2 * size), 0);
    const HBITMAP mask = CreateBitmap(size, size, 1, 1, zeros.data());
    ICONINFO info{};
    info.fIcon = TRUE;
    info.hbmColor = colour;
    info.hbmMask = mask;
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(colour);
    DeleteObject(mask);
    return icon != nullptr ? icon : LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
}

NOTIFYICONDATAW icon_data(const HWND window) {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof data;
    data.hWnd = window;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = tray_message;
    data.hIcon = g_icon;
    wcscpy_s(data.szTip, L"hid_share");
    return data;
}

bool add_icon(const HWND window) {
    NOTIFYICONDATAW data = icon_data(window);
    if (!Shell_NotifyIconW(NIM_ADD, &data))
        return false;
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
    return true;
}

void show_menu(const HWND window) {
    const HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, open_command, L"Open hid_share");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, quit_command, L"Stop hid_share");
    SetMenuDefaultItem(menu, open_command, FALSE);
    POINT at{};
    GetCursorPos(&at);
    // Without this the menu stays open when the user clicks elsewhere.
    SetForegroundWindow(window);
    const UINT chosen = static_cast<UINT>(TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, 0, window, nullptr));
    DestroyMenu(menu);
    PostMessageW(window, WM_NULL, 0, 0);
    if (chosen == open_command && g_actions->open)
        g_actions->open();
    else if (chosen == quit_command && g_actions->quit)
        g_actions->quit();
}

LRESULT CALLBACK window_proc(const HWND window, const UINT message, const WPARAM wparam,
                             const LPARAM lparam) {
    if (message == tray_message) {
        // NOTIFYICON_VERSION_4: the event is in the low word of lparam. A left
        // click comes as WM_LBUTTONDOWN, WM_LBUTTONUP and then NIN_SELECT, a
        // right click as WM_RBUTTONDOWN, WM_RBUTTONUP and then WM_CONTEXTMENU:
        // only the last of each is acted on, or the window would be opened
        // twice and the menu shown again once it closed.
        switch (LOWORD(lparam)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
            if (g_actions->open)
                g_actions->open();
            break;
        case WM_CONTEXTMENU:
            show_menu(window);
            break;
        default:
            break;
        }
        return 0;
    }
    if (message == stop_message) {
        PostQuitMessage(0);
        return 0;
    }
    // Explorer started again: the icon is gone and is added once more.
    if (g_taskbar_created != 0 && message == g_taskbar_created) {
        add_icon(window);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace

bool run_tray(const TrayActions& actions, std::string& why) {
    g_actions = &actions;
    g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.lpfnWndProc = window_proc;
    type.hInstance = instance;
    type.lpszClassName = L"hid_share_tray";
    RegisterClassW(&type);
    // A hidden top-level window: a message-only one never gets TaskbarCreated.
    const HWND window = CreateWindowExW(0, type.lpszClassName, L"hid_share tray", 0, 0, 0, 0, 0,
                                        nullptr, nullptr, instance, nullptr);
    if (window == nullptr) {
        why = "the tray window could not be created";
        return false;
    }
    // The daemon runs as administrator; Explorer (not elevated) must still be
    // able to send it TaskbarCreated.
    ChangeWindowMessageFilterEx(window, g_taskbar_created, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(window, tray_message, MSGFLT_ALLOW, nullptr);
    g_icon = make_icon();
    // Explorer may not be up yet right after login: the icon is added when it
    // sends TaskbarCreated.
    add_icon(window);
    g_window.store(window);
    // A stop that came before the window was there.
    if (g_stop.load())
        PostQuitMessage(0);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    g_window.store(nullptr);
    NOTIFYICONDATAW data = icon_data(window);
    Shell_NotifyIconW(NIM_DELETE, &data);
    DestroyWindow(window);
    DestroyIcon(g_icon);
    g_icon = nullptr;
    return true;
}

void stop_tray() {
    g_stop.store(true);
    if (const HWND window = g_window.load())
        PostMessageW(window, stop_message, 0, 0);
}

} // namespace hids
