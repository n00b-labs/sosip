#pragma once

// Local control channel for the running sosip window, for agents (MCP):
// HTTP on 127.0.0.1 only, port and a per-run token written to
// %APPDATA%\sosip\control.json. The server thread only queues requests;
// every command is carried out on the UI thread by control_process(), as if
// the matching button or tab had been pressed. No mouse, no screen
// capture from outside: screenshot is taken by this process itself.
//
// Trust: control.json and the token are readable by every process running
// as the same Windows user, so the channel trusts the local user and no
// one else (it listens on 127.0.0.1 only and needs the token).

#include "ui/bridge.h"
#include "support/json.h"

#include <atomic>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct IDXGISwapChain;

bool control_start(UiState &ui, HWND hwnd);
void control_stop(UiState &ui);

// Execute queued commands on the UI thread (call once per frame).
void control_process(UiState &ui);

// Run one command (as the control channel names them: status, press,
// screenshot, ...) on the UI thread and wait for its reply, up to 30 s.
// Any thread but the UI thread; the in-app MCP server's tools use it, so
// both servers share one command executor. It gives up early when *cancel
// becomes true (the calling server is being stopped). status: 200, 400 (refused,
// body {"ok":false,"error","fix"}), 503 (closing) or 504 (timed out).
void control_run(const std::string &command, const sosip::json::Value &args, int &status, std::string &body,
                 const std::atomic<bool> *cancel = nullptr);

// Fail a pending screenshot when no frame can be rendered (minimised
// window, no render target), instead of letting it time out.
void control_fail_pending_capture(const char *reason);

// Capture the pending screenshot from the swap-chain back buffer, if any.
// Call before Present, while the rendered frame is still in the back buffer.
void control_capture_pending(ID3D11Device *device, ID3D11DeviceContext *context,
                             IDXGISwapChain *swap_chain);
