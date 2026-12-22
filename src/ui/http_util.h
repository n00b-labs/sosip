#pragma once

// Minimal HTTP/1.1 over a blocking socket, shared by the control channel
// and the in-app MCP server: one request per connection, then the reply
// with "Connection: close". The caller includes winsock2.h first.

#include <winsock2.h>

#include <atomic>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

struct HttpMessage {
    std::string method;
    std::string path;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    std::string header(const char *name) const; // case-insensitive, "" when absent
};

enum class HttpReadResult { Ok, Closed, TooLarge, Bad };

// Read one request within timeout_ms. Gives up (Closed) when stop becomes
// true: waits in 100 ms select() slices, so a silent client never holds up
// a shutdown.
HttpReadResult http_read_request(SOCKET sock, const std::atomic<bool> &stop, unsigned long timeout_ms,
                                 std::size_t max_header_bytes, std::size_t max_body_bytes, HttpMessage &out);

// Send a reply; an empty content_type sends no body.
bool http_send_reply(SOCKET sock, int status, const std::string &content_type, const std::string &body,
                     const std::vector<std::pair<std::string, std::string>> &extra_headers = {});
