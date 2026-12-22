#include "config/account.h"

#include <chrono>
#include <cstring>
#include <random>
#include <sstream>
#include <iomanip>

namespace sosip {
namespace {

bool has_forbidden(const std::string &s, const char *extra) {
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            std::strchr(extra, c) != nullptr)
            return true;
    }
    return false;
}
} // namespace

// The login goes verbatim into the AOR "<sip:login@server:port>", so
// anything that ends or escapes the user part is refused: the URI
// delimiters @ : ; ? , / and the angle-bracket/quote/escape characters.
bool is_valid_login(const std::string &login) {
    if (login.empty() || has_forbidden(login, "@/;:<>\"?,%\\"))
        return false;
    for (unsigned char c : login)
        if (c < 0x20 || c == 0x7f)
            return false;
    return true;
}

bool is_ipv4(const std::string &text, bool &is_zero) {
    is_zero = true;
    int parts = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '.') {
            if (i == start)
                return false;
            int value = 0;
            for (std::size_t j = start; j < i; ++j) {
                if (text[j] < '0' || text[j] > '9')
                    return false;
                value = value * 10 + (text[j] - '0');
                if (value > 255)
                    return false;
            }
            if (value != 0)
                is_zero = false;
            ++parts;
            start = i + 1;
        }
    }
    return parts == 4;
}

bool is_hostname(const std::string &text) {
    if (text.empty() || text.size() > 253 || text.back() == '.')
        return false;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '.') {
            if (i == start || i - start > 63)
                return false;
            if (text[start] == '-' || text[i - 1] == '-')
                return false;
            for (std::size_t j = start; j < i; ++j) {
                char c = text[j];
                bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '-';
                if (!ok)
                    return false;
            }
            start = i + 1;
        }
    }
    return true;
}

bool is_valid_server(const std::string &server) {
    if (server.empty() || has_forbidden(server, "@/;:"))
        return false;
    bool is_zero = false;
    // Pure digits-and-dots must be a valid IPv4 address, not a hostname.
    bool all_digits_dots = true;
    for (char c : server)
        if (!((c >= '0' && c <= '9') || c == '.'))
            all_digits_dots = false;
    if (all_digits_dots)
        return is_ipv4(server, is_zero) && !is_zero;
    return is_hostname(server);
}

bool validate_account(Account &account, std::string &error) {
    if (account.id.empty()) {
        error = "account id must not be empty";
        return false;
    }
    if (!is_valid_login(account.login)) {
        error = "login must be non-empty and contain no whitespace or any of @ : ; / ? , < > \" % \\";
        return false;
    }
    if (!is_valid_server(account.server)) {
        error = "server must be a hostname or IPv4 address and not 0.0.0.0";
        return false;
    }
    if (account.port < 1 || account.port > 65535) {
        error = "port must be in range 1..65535";
        return false;
    }
    if (account.transport != "udp" && account.transport != "tcp") {
        error = "transport must be 'udp' or 'tcp'";
        return false;
    }
    if (account.regint < 60 || account.regint > 3600) {
        error = "regint must be in range 60..3600";
        return false;
    }
    if (!account.auth_user.empty() && !is_valid_login(account.auth_user)) {
        error = "auth_user must contain no whitespace or any of @ : ; / ? , < > \" % \\";
        return false;
    }
    if (account.password.empty() ||
        account.password.find_first_of("\r\n") != std::string::npos) {
        error = "password must be non-empty and contain no newline";
        return false;
    }
    // Device IDs are validated only for non-emptiness sanity here: an
    // empty value means the system default, and whether a non-empty ID
    // exists is checked at runtime against the enumerated devices.
    auto device_ok = [](const std::string &dev) {
        for (unsigned char c : dev)
            if (c <= 0x20 || c == 0x7f)
                return false;
        return true;
    };
    if (!device_ok(account.audio_source_dev)) {
        error = "audio_source_dev must not contain whitespace";
        return false;
    }
    if (!device_ok(account.audio_player_dev)) {
        error = "audio_player_dev must not contain whitespace";
        return false;
    }
    if (account.auth_user.empty())
        account.auth_user = account.login;
    return true;
}

namespace {

std::string lower_ascii(std::string_view text) {
    std::string out(text);
    for (char &c : out)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return out;
}

} // namespace

bool password_needed_again(const Account &stored, const Account &edited) {
    return lower_ascii(stored.server) != lower_ascii(edited.server) || stored.port != edited.port;
}

bool may_use_credentials(std::string_view host, std::string_view params, const Account &account) {
    return !host.empty() && lower_ascii(host) == lower_ascii(account.server) &&
           lower_ascii(params).find("maddr") == std::string::npos;
}

std::string generate_account_id() {
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::random_device rd;
    std::ostringstream oss;
    oss << "acc-" << std::hex << std::setw(16) << std::setfill('0')
        << static_cast<unsigned long long>(now) << std::setw(8)
        << static_cast<unsigned>(rd()) << static_cast<unsigned>(rd());
    return oss.str();
}

} // namespace sosip
