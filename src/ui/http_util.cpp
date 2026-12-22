#include <winsock2.h>

#include "ui/http_util.h"

#include <cctype>
#include <chrono>
#include <cstdlib>

namespace {

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s) {
    std::size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t'))
        ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r'))
        --e;
    return s.substr(b, e - b);
}

int recv_until(SOCKET sock, char *buf, int len, const std::atomic<bool> &stop,
               std::chrono::steady_clock::time_point deadline) {
    while (!stop.load()) {
        if (std::chrono::steady_clock::now() >= deadline)
            return -1;
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(sock, &read_set);
        timeval tv{0, 100000};
        const int ready = select(0, &read_set, nullptr, nullptr, &tv);
        if (ready < 0)
            return -1;
        if (ready > 0)
            return ::recv(sock, buf, len, 0);
    }
    return -1;
}

bool send_all(SOCKET sock, const char *data, std::size_t len) {
    while (len > 0) {
        const int sent = ::send(sock, data, static_cast<int>(len), 0);
        if (sent <= 0)
            return false;
        data += sent;
        len -= static_cast<std::size_t>(sent);
    }
    return true;
}

const char *reason_phrase(int status) {
    switch (status) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    }
    return "Error";
}

} // namespace

std::string HttpMessage::header(const char *name) const {
    const std::string want = lower(name);
    for (const auto &[k, v] : headers)
        if (lower(k) == want)
            return v;
    return {};
}

HttpReadResult http_read_request(SOCKET sock, const std::atomic<bool> &stop, unsigned long timeout_ms,
                                 std::size_t max_header_bytes, std::size_t max_body_bytes, HttpMessage &out) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::string data;
    char buf[8192];
    std::size_t sep = std::string::npos;
    while ((sep = data.find("\r\n\r\n")) == std::string::npos) {
        if (data.size() > max_header_bytes)
            return HttpReadResult::TooLarge;
        const int got = recv_until(sock, buf, sizeof(buf), stop, deadline);
        if (got <= 0)
            return HttpReadResult::Closed; // closed, error, deadline or shutdown
        data.append(buf, static_cast<std::size_t>(got));
    }
    const std::string head = data.substr(0, sep);
    out.body = data.substr(sep + 4);
    // Request line: METHOD SP PATH SP VERSION
    const std::size_t line_end = head.find("\r\n");
    const std::string request_line = head.substr(0, line_end);
    const std::size_t sp1 = request_line.find(' ');
    const std::size_t sp2 = sp1 == std::string::npos ? std::string::npos : request_line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos)
        return HttpReadResult::Bad;
    out.method = request_line.substr(0, sp1);
    out.path = request_line.substr(sp1 + 1, sp2 - sp1 - 1);
    out.headers.clear();
    std::size_t pos = line_end;
    while (pos != std::string::npos && pos < head.size()) {
        const std::size_t start = pos + 2;
        const std::size_t end = head.find("\r\n", start);
        const std::string line = head.substr(start, end == std::string::npos ? std::string::npos : end - start);
        const std::size_t colon = line.find(':');
        if (colon != std::string::npos)
            out.headers.emplace_back(trim(line.substr(0, colon)), trim(line.substr(colon + 1)));
        pos = end;
    }
    std::size_t content_length = 0;
    if (const std::string length_text = out.header("Content-Length"); !length_text.empty()) {
        char *end = nullptr;
        const unsigned long long n = std::strtoull(length_text.c_str(), &end, 10);
        if (!end || *end != '\0')
            return HttpReadResult::Bad;
        if (n > max_body_bytes)
            return HttpReadResult::TooLarge;
        content_length = static_cast<std::size_t>(n);
    }
    while (out.body.size() < content_length) {
        const int got = recv_until(sock, buf, sizeof(buf), stop, deadline);
        if (got <= 0)
            return HttpReadResult::Closed;
        out.body.append(buf, static_cast<std::size_t>(got));
    }
    out.body.resize(content_length);
    return HttpReadResult::Ok;
}

bool http_send_reply(SOCKET sock, int status, const std::string &content_type, const std::string &body,
                     const std::vector<std::pair<std::string, std::string>> &extra_headers) {
    std::string resp = "HTTP/1.1 " + std::to_string(status) + " " + reason_phrase(status) + "\r\n";
    if (!content_type.empty())
        resp += "Content-Type: " + content_type + "\r\n";
    for (const auto &[k, v] : extra_headers)
        resp += k + ": " + v + "\r\n";
    resp += "Content-Length: " + std::to_string(content_type.empty() ? 0 : body.size()) +
            "\r\nConnection: close\r\n\r\n";
    if (!content_type.empty())
        resp += body;
    return send_all(sock, resp.data(), resp.size());
}
