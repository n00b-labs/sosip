#pragma once

// The in-app MCP server's protocol layer: Streamable HTTP requests in, HTTP
// replies out, JSON-RPC 2.0 and the tools on top of a Backend that runs the
// window's control commands. No sockets, no UI: the listener lives in
// src/ui/mcp_server.cpp, and unit tests drive this with a fake Backend.
//
// Protocol: the initialize-based lifecycle of MCP 2025-11-25, 2025-06-18 and
// 2025-03-26 (a client asking for another version gets 2025-11-25). One
// endpoint, POST /mcp, answered with application/json; no SSE stream (GET
// and DELETE: 405) and no sessions (no Mcp-Session-Id is minted; one sent
// by a client is ignored). A 2026-07-28 request (version in _meta) gets
// UnsupportedProtocolVersionError (-32022) listing the versions above, and
// server/discover answers with them, so such a client can fall back.
//
// Security: the listener binds 127.0.0.1 only. A request with an Origin
// header must come from a loopback origin (DNS-rebinding protection: 403
// otherwise); requests without one (command-line clients) are allowed.
// The Host header must be loopback too, and a request must be sent as
// application/json (415 otherwise): a page on another local port cannot
// send that without a CORS preflight, which is never answered.
// With require_token, "Authorization: Bearer <token>" is needed (401).

#include "support/json.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sosip::mcp {

struct HttpRequest {
    std::string method; // "POST", "GET", ...
    std::string path;   // "/mcp"; a query string is ignored
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    // Value of a header (name case-insensitive), "" when absent.
    std::string header(std::string_view name) const;
};

struct HttpReply {
    int status = 200;
    std::string content_type; // empty: no body
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
};

struct ServerConfig {
    bool require_token = false;
    std::string token;
    std::string version; // "sosip 0.1.0 (abc1234), baresip 4.14.0", for serverInfo and get_status
};

// What the tools need from the window.
class Backend {
public:
    virtual ~Backend() = default;
    // One control command, carried out on the UI thread as the control
    // channel does: status 200 with {"ok":true,...}, else an HTTP-like error
    // status with {"ok":false,"error":...,"fix":...}.
    virtual void run(const std::string &command, const json::Value &args, int &status,
                     std::string &body) = 0;
    // The window's picture as PNG bytes. path: keep it there (a new .png);
    // empty: a temporary file that is removed. false with a reason.
    virtual bool screenshot(const std::string &path, std::string &png, std::string &error) = 0;
};

// Newest first: the versions initialize can agree on.
const std::vector<std::string> &supported_versions();

// True for no Origin, or an http(s) origin on 127.0.0.1, localhost or [::1].
bool origin_allowed(std::string_view origin);

// True for 127.0.0.1, localhost or [::1], with an optional :port.
bool loopback_host(std::string_view host);

// The JSON array tools/list returns (from tool_defs.inc).
const json::Value &tool_definitions();

HttpReply handle(const HttpRequest &request, const ServerConfig &config, Backend &backend);

// The line to give an MCP client, e.g. Claude Code:
// claude mcp add --transport http sosip-app http://127.0.0.1:<port>/mcp
// [--header "Authorization: Bearer <token>"].
std::string client_config_line(int port, bool require_token, const std::string &token);

} // namespace sosip::mcp
