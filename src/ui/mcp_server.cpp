// winsock2.h before windows.h (pulled in by control.h).
#include <winsock2.h>
#include <ws2tcpip.h>

#include "ui/mcp_server.h"

#include "mcp/protocol.h"
#include "support/version.h"
#include "ui/control.h"
#include "ui/http_util.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#include <bcrypt.h>

// From baresip.h, which needs re.h first and clashes with namespace ui.
extern "C" const char *baresip_version(void);

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace {

namespace json = sosip::json;

constexpr unsigned long kReceiveTimeoutMs = 5000;
constexpr std::size_t kMaxHeaderBytes = 16 * 1024;
constexpr std::size_t kMaxBodyBytes = 1024 * 1024;

struct McpServer {
    std::mutex mutex;           // guards auth
    bool require_token = false;
    std::string token;
    std::atomic<bool> stop{false};
    std::atomic<int> busy{0};
    std::thread thread;
    SOCKET listen_socket = INVALID_SOCKET;
    bool wsa = false;
};

McpServer g_mcp;

// UTF-8 text <-> filesystem paths (C++20: u8string is std::u8string).
std::filesystem::path path_from_utf8(const std::string &text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::string utf8_of(const std::filesystem::path &path) {
    const std::u8string u = path.u8string();
    return std::string(u.begin(), u.end());
}

std::string version_text() {
    return std::string("sosip ") + SOSIP_VERSION + ", baresip " + baresip_version();
}

// Tools run the window's commands on the UI thread.
class WindowBackend : public sosip::mcp::Backend {
public:
    void run(const std::string &command, const json::Value &args, int &status, std::string &body) override {
        control_run(command, args, status, body);
    }

    bool screenshot(const std::string &path, std::string &png, std::string &error) override {
        std::filesystem::path target = path_from_utf8(path);
        const bool keep = !path.empty();
        std::error_code ec;
        if (keep) {
            if (std::filesystem::exists(target, ec)) {
                error = path + " exists already; it is not overwritten.\nFix: give another name, or leave path empty.";
                return false;
            }
            if (!std::filesystem::is_directory(target.parent_path(), ec)) {
                error = "the folder " + utf8_of(target.parent_path()) +
                        " does not exist.\nFix: make it first, or leave path empty.";
                return false;
            }
        } else {
            target = std::filesystem::temp_directory_path(ec) /
                     ("sosip-mcp-" + sosip_random_suffix() + ".png");
        }
        json::Value args;
        args.type = json::Value::Type::Object;
        json::Value p;
        p.type = json::Value::Type::String;
        p.str = utf8_of(target);
        args.object.emplace_back("path", std::move(p));
        int status = 0;
        std::string body;
        control_run("screenshot", args, status, body);
        if (status != 200) {
            json::Value reply;
            std::string parse_error, text, fix;
            if (json::parse(body, reply, parse_error)) {
                reply.get_string("error", text);
                reply.get_string("fix", fix);
            }
            error = (text.empty() ? "HTTP " + std::to_string(status) : text) + (fix.empty() ? "" : "\nFix: " + fix);
            return false;
        }
        std::ifstream in(target, std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        png = ss.str();
        in.close();
        if (!keep)
            std::filesystem::remove(target, ec);
        if (png.empty()) {
            error = "the picture file could not be read";
            return false;
        }
        return true;
    }

private:
    static std::string sosip_random_suffix() {
        const std::string t = mcp_make_token();
        return t.empty() ? std::to_string(GetTickCount64()) : t.substr(0, 12);
    }
};

void handle_client(SOCKET sock) {
    const DWORD timeout = kReceiveTimeoutMs;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
    HttpMessage message;
    switch (http_read_request(sock, g_mcp.stop, kReceiveTimeoutMs, kMaxHeaderBytes, kMaxBodyBytes, message)) {
    case HttpReadResult::Ok: break;
    case HttpReadResult::TooLarge: http_send_reply(sock, 413, "", ""); return;
    case HttpReadResult::Bad: http_send_reply(sock, 400, "", ""); return;
    case HttpReadResult::Closed: return;
    }
    sosip::mcp::HttpRequest request;
    request.method = message.method;
    request.path = message.path;
    request.headers = message.headers;
    request.body = std::move(message.body);
    sosip::mcp::ServerConfig config;
    {
        std::lock_guard<std::mutex> lock(g_mcp.mutex);
        config.require_token = g_mcp.require_token;
        config.token = g_mcp.token;
    }
    config.version = version_text();
    WindowBackend backend;
    const sosip::mcp::HttpReply reply = sosip::mcp::handle(request, config, backend);
    http_send_reply(sock, reply.status, reply.content_type, reply.body, reply.headers);
}

void server_loop(SOCKET listen_socket) {
    while (!g_mcp.stop.load()) {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(listen_socket, &read_set);
        timeval tv{0, 200000};
        if (select(0, &read_set, nullptr, nullptr, &tv) <= 0)
            continue;
        SOCKET client = accept(listen_socket, nullptr, nullptr);
        if (client == INVALID_SOCKET)
            continue;
        ++g_mcp.busy;
        handle_client(client);
        closesocket(client);
        --g_mcp.busy;
    }
}

} // namespace

std::string mcp_make_token() {
    unsigned char bytes[32] = {};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return {};
    std::string out;
    char buf[3];
    for (unsigned char b : bytes) {
        std::snprintf(buf, sizeof(buf), "%02x", b);
        out += buf;
    }
    return out;
}

bool mcp_server_start(const McpListenConfig &config, std::string &error) {
    mcp_server_stop();
    if (config.port < 1024 || config.port > 65535) {
        error = "port must be 1024-65535";
        return false;
    }
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        error = "WSAStartup failed";
        return false;
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        error = "socket failed (" + std::to_string(WSAGetLastError()) + ")";
        WSACleanup();
        return false;
    }
    // Nobody else may bind this address while we hold it, and we never share it.
    BOOL exclusive = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&exclusive), sizeof(exclusive));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1 only
    addr.sin_port = htons(static_cast<u_short>(config.port));
    if (bind(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 || listen(s, 8) != 0) {
        const int e = WSAGetLastError();
        error = e == WSAEADDRINUSE || e == WSAEACCES
                    ? "Port " + std::to_string(config.port) + " is in use (another program?)"
                    : "cannot listen on 127.0.0.1:" + std::to_string(config.port) + " (error " + std::to_string(e) + ")";
        closesocket(s);
        WSACleanup();
        return false;
    }
    mcp_server_set_auth(config.require_token, config.token);
    g_mcp.stop = false;
    g_mcp.listen_socket = s;
    g_mcp.wsa = true;
    g_mcp.thread = std::thread(server_loop, s);
    return true;
}

void mcp_server_stop() {
    if (!g_mcp.thread.joinable())
        return;
    g_mcp.stop = true;
    g_mcp.thread.join();
    closesocket(g_mcp.listen_socket);
    g_mcp.listen_socket = INVALID_SOCKET;
    if (g_mcp.wsa)
        WSACleanup();
    g_mcp.wsa = false;
}

bool mcp_server_running() { return g_mcp.thread.joinable(); }

int mcp_server_busy() { return g_mcp.busy.load(); }

void mcp_server_set_auth(bool require_token, const std::string &token) {
    std::lock_guard<std::mutex> lock(g_mcp.mutex);
    g_mcp.require_token = require_token;
    g_mcp.token = token;
}
