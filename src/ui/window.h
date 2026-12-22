#pragma once

// Win32 + DX11 + RmlUi window shell: HWND creation, DX11 device/swapchain,
// RmlUi initialisation and the PeekMessage render loop. UI logic lives in
// bridge.cpp. Returns a process exit code: 0 on normal close, 1 on init
// failure.
int run_window();
