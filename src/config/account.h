#pragma once

#include <string>

namespace sosip {

struct Account {
    std::string id;
    std::string display_name;
    std::string login;
    std::string server;
    int port = 5060;
    std::string transport = "udp"; // "udp" | "tcp"
    std::string auth_user;         // defaults to login
    std::string password;          // in memory only; never serialized
    int regint = 3600;             // 60..3600
    std::string audio_source_dev;  // WASAPI device ID; empty = default
    std::string audio_player_dev;  // WASAPI device ID; empty = default

    std::string effective_auth_user() const {
        return auth_user.empty() ? login : auth_user;
    }
};

// Validate all fields. On failure, error describes the first problem.
// Applies the auth_user default in place when it is empty.
bool validate_account(Account &account, std::string &error);
bool is_valid_login(const std::string &login);
bool is_valid_server(const std::string &server);
bool is_ipv4(const std::string &text, bool &is_zero);
bool is_hostname(const std::string &text);
std::string generate_account_id();

} // namespace sosip
