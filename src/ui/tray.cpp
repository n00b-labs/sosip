#include "ui/tray.h"

#include <windows.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <windowsx.h>

#include <string>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "winmm.lib")

namespace {

constexpr UINT kIconId = 1;

enum MenuId : UINT {
    kOpen = 1, kAnswer, kReject, kHangup, kEditAccount, kAddAccount, kSettings,
    kDnd, kAutoAnswer, kOnTop, kExit,
    kAccountFirst = 100, // + the account's index
};

struct TrayState {
    bool added = false;
    bool hint_shown = false; // "still running" balloon, once per run
    bool ringing = false;
    std::wstring tip;
};
TrayState g_tray;

std::wstring wide(const std::string &s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

// Account names go into a menu, where '&' would mark a shortcut letter.
std::wstring menu_text(const std::string &s) {
    std::string out;
    for (char c : s)
        out += c == '&' ? std::string("&&") : std::string(1, c);
    return wide(out);
}

std::string label(const sosip::Account &a) {
    return a.display_name.empty() ? a.login + "@" + a.server : a.display_name;
}

NOTIFYICONDATAW icon_data(HWND hwnd) {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = hwnd;
    data.uID = kIconId;
    return data;
}

void hide_window(HWND hwnd) {
    ShowWindow(hwnd, SW_HIDE);
    if (g_tray.hint_shown || !g_tray.added)
        return;
    g_tray.hint_shown = true;
    NOTIFYICONDATAW data = icon_data(hwnd);
    data.uFlags = NIF_INFO;
    data.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    wcscpy_s(data.szInfoTitle, L"sosip is still running");
    wcscpy_s(data.szInfo, L"Calls keep arriving. Right-click this icon and choose Exit to close it.");
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

void toggle_on_top(UiState &ui, HWND hwnd) {
    bool &on = ui.settings.settings.always_on_top;
    on = !on;
    SetWindowPos(hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    std::string error;
    if (!ui.settings.save(error))
        bridge_log(ui, "Settings not saved: " + error);
}

void run(UiState &ui, const char *what, const std::string &error) {
    if (!error.empty())
        bridge_log(ui, std::string("Cannot ") + what + ": " + error);
}

void show_menu(UiState &ui, HWND hwnd, int x, int y) {
    const auto state = ui.call.state();
    const bool incoming = state == sosip::CallState::IncomingRinging;
    const auto &settings = ui.settings.settings;
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;
    const auto item = [&](UINT id, const std::wstring &text, UINT flags = 0) {
        AppendMenuW(menu, MF_STRING | flags, id, text.c_str());
    };
    const auto line = [&] { AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); };
    item(kOpen, L"Open sosip");
    if (incoming) {
        line();
        item(kAnswer, L"Answer");
        item(kReject, L"Reject");
    } else if (ui.call.can_hangup()) {
        line();
        item(kHangup, L"Hang up");
    }
    line();
    for (std::size_t i = 0; i < ui.store.accounts.size() && i < 50; ++i)
        item(kAccountFirst + static_cast<UINT>(i), menu_text(label(ui.store.accounts[i])),
             static_cast<int>(i) == ui.selected_account ? MF_CHECKED : 0);
    item(kEditAccount, L"Edit account", ui.selected_account < 0 ? MF_GRAYED : 0);
    item(kAddAccount, L"Add account...");
    item(kSettings, L"Settings");
    line();
    item(kDnd, L"Do not disturb", settings.dnd ? MF_CHECKED : 0);
    item(kAutoAnswer, L"Auto answer", settings.auto_answer ? MF_CHECKED : 0);
    item(kOnTop, L"Always on top", settings.always_on_top ? MF_CHECKED : 0);
    line();
    item(kExit, L"Exit");
    SetMenuDefaultItem(menu, kOpen, FALSE);
    // Without these two calls the menu stays open after a click elsewhere.
    SetForegroundWindow(hwnd);
    const UINT id = static_cast<UINT>(TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, x, y, 0, hwnd, nullptr));
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    switch (id) {
    case 0: break;
    case kOpen: show_window(hwnd); break;
    case kAnswer:
        show_window(hwnd);
        run(ui, "answer", bridge_press_action(ui, "accept"));
        break;
    case kReject: run(ui, "reject", bridge_press_action(ui, "reject")); break;
    case kHangup: run(ui, "hang up", bridge_press_action(ui, "hangup")); break;
    case kEditAccount:
    case kAddAccount:
        bridge_set_tab(ui, ui::Tab::Account);
        show_window(hwnd);
        run(ui, "open the account",
            bridge_account_action(ui, ui.selected_account, id == kAddAccount ? "new" : "edit"));
        break;
    case kSettings:
        bridge_set_tab(ui, ui::Tab::Account);
        show_window(hwnd);
        break;
    case kDnd: run(ui, "change do not disturb", bridge_press_action(ui, "dnd")); break;
    case kAutoAnswer: run(ui, "change auto answer", bridge_press_action(ui, "aa")); break;
    case kOnTop: toggle_on_top(ui, hwnd); break;
    case kExit: PostMessageW(hwnd, WM_APP_EXIT, 0, 0); break;
    default:
        run(ui, "switch accounts",
            bridge_account_action(ui, static_cast<int>(id - kAccountFirst), "use"));
    }
}

void start_ring() {
    wchar_t dir[MAX_PATH] = {};
    const UINT n = GetSystemWindowsDirectoryW(dir, MAX_PATH);
    const std::wstring file = std::wstring(dir, n < MAX_PATH ? n : 0) + L"\\Media\\Ring01.wav";
    if (!PlaySoundW(file.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_LOOP | SND_NODEFAULT))
        PlaySoundW(L"SystemExclamation", nullptr, SND_ALIAS | SND_ASYNC | SND_LOOP);
}

} // namespace

void show_window(HWND hwnd) {
    ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd);
}

void tray_add(HWND hwnd) {
    NOTIFYICONDATAW data = icon_data(hwnd);
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = WM_APP_TRAY;
    data.hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));
    wcscpy_s(data.szTip, L"sosip");
    g_tray.added = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
    g_tray.tip.clear();
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
}

void tray_remove(HWND hwnd) {
    if (g_tray.ringing)
        PlaySoundW(nullptr, nullptr, 0);
    g_tray.ringing = false;
    if (!g_tray.added)
        return;
    NOTIFYICONDATAW data = icon_data(hwnd);
    Shell_NotifyIconW(NIM_DELETE, &data);
    g_tray.added = false;
}

bool tray_message(UiState &ui, HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    static const UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (msg == taskbar_created) { // Explorer restarted: its icons are gone
        tray_add(hwnd);
        return true;
    }
    if (msg == WM_CLOSE && g_tray.added) { // no icon, no way back: then close
        hide_window(hwnd);
        return true;
    }
    if (msg == WM_APP_EXIT) {
        // A call that is still going on ends here and belongs in the history,
        // so its last events are taken while there is a window to get them.
        ui.engine.stop();
        MSG last;
        while (PeekMessageW(&last, hwnd, WM_APP_ENGINE_EVENT, WM_APP_ENGINE_EVENT, PM_REMOVE))
            DispatchMessageW(&last);
        DestroyWindow(hwnd);
        return true;
    }
    if (msg != WM_APP_TRAY)
        return false;
    switch (LOWORD(lparam)) {
    case NIN_SELECT:
    case NIN_KEYSELECT:
        if (IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetForegroundWindow() == hwnd)
            hide_window(hwnd);
        else
            show_window(hwnd);
        break;
    case WM_CONTEXTMENU:
        show_menu(ui, hwnd, GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam));
        break;
    }
    return true;
}

void tray_tick(UiState &ui, HWND hwnd) {
    const bool ringing = ui.call.state() == sosip::CallState::IncomingRinging;
    if (ringing != g_tray.ringing) {
        g_tray.ringing = ringing;
        if (ringing) {
            start_ring();
            bridge_set_tab(ui, ui::Tab::Phone);
            show_window(hwnd);
            // Windows may refuse to take the focus from another program:
            // the taskbar button then flashes until the window is opened.
            FLASHWINFO flash{sizeof(flash), hwnd, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0};
            FlashWindowEx(&flash);
        } else {
            PlaySoundW(nullptr, nullptr, 0);
        }
    }
    std::string tip = "sosip - ";
    if (ringing)
        tip += "incoming call";
    else if (!ui.call.idle())
        tip += "in a call";
    else if (!ui.engine_running)
        tip += "engine stopped";
    else if (ui.selected_account < 0)
        tip += "no account";
    else
        tip += ui.registered ? "online" : ui.registering ? "registering" : "not registered";
    const std::wstring text = wide(tip);
    if (!g_tray.added || text == g_tray.tip)
        return;
    g_tray.tip = text;
    NOTIFYICONDATAW data = icon_data(hwnd);
    data.uFlags = NIF_TIP | NIF_SHOWTIP;
    wcsncpy_s(data.szTip, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}
