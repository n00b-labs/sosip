#pragma once

// The in-app MCP server: Streamable HTTP on 127.0.0.1:<port>/mcp, run by a
// thread of its own. The protocol and the tools are in src/mcp/protocol.*;
// every tool runs the window's control commands through control_run() on
// the UI thread, the same executor the control channel uses.

#include <string>

struct McpListenConfig {
    int port = 8765;
    bool require_token = false;
    std::string token;
};

// Bind 127.0.0.1:port and start answering. False, with a reason such as
// "port 8765 is in use", when it cannot listen. Stops a running server first.
bool mcp_server_start(const McpListenConfig &config, std::string &error);
// Stop listening and join the thread; requests in progress finish first.
void mcp_server_stop();
bool mcp_server_running();
// Requests being answered right now: a restart waits until this is 0, so a
// tool that changes the server's settings gets its answer first.
int mcp_server_busy();
// Token settings for the next request, without a restart.
void mcp_server_set_auth(bool require_token, const std::string &token);

// 256 random bits (BCryptGenRandom) as 64 hex characters; "" on failure.
std::string mcp_make_token();
