#include "support/errors.h"

#include <cerrno>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace sosip {
namespace {

std::string lower(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool contains(const std::string &haystack, const char *needle) {
    return haystack.find(needle) != std::string::npos;
}

MappedError make(ErrorCode code, const std::string &message) {
    return {code, message};
}

} // namespace

const char *error_code_name(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::AuthFailed: return "AuthFailed";
    case ErrorCode::NotFound: return "NotFound";
    case ErrorCode::Busy: return "Busy";
    case ErrorCode::ServerError: return "ServerError";
    case ErrorCode::Timeout: return "Timeout";
    case ErrorCode::NetworkUnreachable: return "NetworkUnreachable";
    case ErrorCode::InvalidAccount: return "InvalidAccount";
    case ErrorCode::Unknown: return "Unknown";
    }
    return "Unknown";
}

bool parse_sip_status(const char *text, int &status_out) {
    if (!text || !std::isdigit(static_cast<unsigned char>(text[0])))
        return false;
    char *end = nullptr;
    long value = std::strtol(text, &end, 10);
    if (end == text || end - text < 3 || value < 100 || value > 999)
        return false;
    status_out = static_cast<int>(value);
    return true;
}

MappedError map_bevent_text(const char *text) {
    if (!text || !*text)
        return make(ErrorCode::Unknown, "registration failed");
    int status = 0;
    if (parse_sip_status(text, status)) {
        switch (status) {
        case 200:
            return make(ErrorCode::Ok, "registered");
        case 401:
        case 407:
        case 403:
            return make(ErrorCode::AuthFailed, text);
        case 404:
        case 481:
            return make(ErrorCode::NotFound, text);
        case 480:
        case 486:
            return make(ErrorCode::Busy, text);
        default:
            if ((status >= 300 && status < 400 && status != 100) ||
                status >= 500)
                return make(ErrorCode::ServerError, text);
            return make(ErrorCode::Unknown, text);
        }
    }
    std::string low = lower(text);
    // re formats Winsock errors as "<strerror> [<code>]" (e.g. "Unknown
    // error [10061]"): name the common ones.
    struct Wsa { const char *tag; ErrorCode code; const char *message; };
    static const Wsa kWsa[] = {
        {"[10060]", ErrorCode::Timeout, "connection timed out"},
        {"[10061]", ErrorCode::NetworkUnreachable, "connection refused"},
        {"[10051]", ErrorCode::NetworkUnreachable, "network unreachable"},
        {"[10065]", ErrorCode::NetworkUnreachable, "host unreachable"},
        {"[10049]", ErrorCode::NetworkUnreachable, "address not available"},
        {"[11001]", ErrorCode::NetworkUnreachable, "host not found"},
    };
    for (const Wsa &w : kWsa)
        if (contains(low, w.tag))
            return make(w.code, std::string(w.message) + " " + w.tag);
    if (contains(low, "etimedout") || contains(low, "timed out") ||
        contains(low, "timeout") || contains(low, "connection timed out"))
        return make(ErrorCode::Timeout, text);
    if (contains(low, "econnrefused") || contains(low, "connection refused") ||
        contains(low, "ehostunreach") || contains(low, "host unreachable") ||
        contains(low, "enetunreach") || contains(low, "network is unreachable") ||
        contains(low, "getaddrinfo") || contains(low, "eai_") ||
        contains(low, "name or service not known") ||
        contains(low, "dns") || contains(low, "could not resolve") ||
        contains(low, "no such host"))
        return make(ErrorCode::NetworkUnreachable, text);
    return make(ErrorCode::Unknown, text);
}

MappedError map_errno(int errnum) {
    switch (errnum) {
    case ETIMEDOUT:
        return make(ErrorCode::Timeout, "timed out");
    case ECONNREFUSED:
        return make(ErrorCode::NetworkUnreachable, "connection refused");
    case EHOSTUNREACH:
        return make(ErrorCode::NetworkUnreachable, "host unreachable");
    case ENETUNREACH:
        return make(ErrorCode::NetworkUnreachable, "network unreachable");
    default: {
        const char *msg = std::strerror(errnum);
        return map_bevent_text(msg ? msg : "unknown error");
    }
    }
}

MappedError map_timeout(int timeout_ms) {
    return make(ErrorCode::Timeout,
                "registration timed out after " + std::to_string(timeout_ms) + " ms");
}

MappedError map_invalid_account(const std::string &detail) {
    return make(ErrorCode::InvalidAccount, detail.empty() ? "invalid account" : detail);
}

} // namespace sosip
