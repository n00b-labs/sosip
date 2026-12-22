#pragma once

#include "ui/bridge.h"

// The notification-area icon. Closing the window hides it here, so calls
// keep arriving; the menu's Exit (or posting WM_APP_EXIT) ends the program.

#define WM_APP_TRAY (WM_APP + 2)
#define WM_APP_EXIT (WM_APP + 3)

void tray_add(HWND hwnd);
void tray_remove(HWND hwnd);

// Handles WM_CLOSE, WM_APP_TRAY, WM_APP_EXIT and the message Explorer sends
// after it restarts. False when the message is not the tray's.
bool tray_message(UiState &ui, HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

// Once per frame, also while the window is hidden: the tooltip, and the ring
// tone with the window brought up while a call is coming in.
void tray_tick(UiState &ui, HWND hwnd);

void show_window(HWND hwnd);
