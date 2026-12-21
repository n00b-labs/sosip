#pragma once

// Win32 + DX11 + ImGui main window, run on the main thread.
// Returns a process exit code: 0 on normal close, 1 on DX11/ImGui init failure.
int run_window();
