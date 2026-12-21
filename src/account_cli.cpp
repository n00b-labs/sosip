#include "account_cli.h"

#include "config/account.h"
#include "config/store.h"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {
int usage_error(const char *message) {
    std::fprintf(stderr, "error: %s\n", message);
    std::fprintf(stderr,
        "usage: sosip --account add --login U --server HOST --port N "
        "[--transport udp|tcp] [--auth-user U] [--display-name NAME] "
        "[--regint N] [--password-stdin]\n"
        "       sosip --account list\n"
        "       sosip --account remove [--id ID] [ID]\n");
    return 2;
}

// Read one line from stdin, stripping a trailing CR/LF only.
bool read_password_stdin(std::string &out) {
    std::string line;
    if (!std::getline(std::cin, line))
        return false;
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    out = line;
    return true;
}

bool parse_int(const std::string &text, int &out) {
    if (text.empty()) return false;
    char *end = nullptr;
    long v = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0' || v < 0 || v > 1000000) return false;
    out = static_cast<int>(v);
    return true;
}
} // namespace

int run_account_cli(int argc, char *argv[]) {
    if (argc < 1)
        return usage_error("missing subcommand: add, list or remove");
    std::string sub = argv[0];
    if (sub == "list") {
        if (argc != 1)
            return usage_error("list takes no arguments");
        sosip::AccountStore store;
        std::string error;
        if (!store.load(error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        for (const auto &a : store.accounts)
            std::printf("%s %s %s:%d\n", a.id.c_str(), a.login.c_str(),
                        a.server.c_str(), a.port);
        return 0;
    }
    if (sub == "remove") {
        std::string id;
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--id") {
                if (i + 1 >= argc) return usage_error("--id requires a value");
                id = argv[++i];
            } else if (id.empty() && !std::string(argv[i]).starts_with("--")) {
                id = argv[i];
            } else {
                return usage_error(("unknown argument: " + std::string(argv[i])).c_str());
            }
        }
        if (id.empty()) return usage_error("remove requires an account id");
        sosip::AccountStore store;
        std::string error;
        if (!store.load(error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        if (!store.remove(id, error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        std::printf("removed %s\n", id.c_str());
        return 0;
    }
    if (sub == "add") {
        sosip::Account account;
        account.id = sosip::generate_account_id();
        bool have_login = false, have_server = false, have_port = false;
        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            auto next_value = [&](const char *name, std::string &out) -> bool {
                if (i + 1 >= argc) {
                    std::fprintf(stderr, "error: %s requires a value\n", name);
                    return false;
                }
                out = argv[++i];
                return true;
            };
            if (arg == "--login") {
                if (!next_value("--login", account.login)) return 2;
                have_login = true;
            } else if (arg == "--server") {
                if (!next_value("--server", account.server)) return 2;
                have_server = true;
            } else if (arg == "--port") {
                std::string v; if (!next_value("--port", v)) return 2;
                if (!parse_int(v, account.port)) return usage_error("--port must be an integer");
                have_port = true;
            } else if (arg == "--transport") {
                if (!next_value("--transport", account.transport)) return 2;
            } else if (arg == "--auth-user") {
                if (!next_value("--auth-user", account.auth_user)) return 2;
            } else if (arg == "--display-name") {
                if (!next_value("--display-name", account.display_name)) return 2;
            } else if (arg == "--regint") {
                std::string v; if (!next_value("--regint", v)) return 2;
                if (!parse_int(v, account.regint)) return usage_error("--regint must be an integer");
            } else if (arg == "--password-stdin") {
                // Accepted for symmetry with --register; password is always stdin.
            } else {
                return usage_error(("unknown argument: " + arg).c_str());
            }
        }
        if (!have_login || !have_server || !have_port)
            return usage_error("add requires --login, --server and --port");
        if (!read_password_stdin(account.password))
            return usage_error("password required on stdin");
        std::string error;
        if (!sosip::validate_account(account, error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 2;
        }
        sosip::AccountStore store;
        if (!store.load(error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        if (!store.add(account, error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        std::printf("added %s\n", account.id.c_str());
        return 0;
    }
    return usage_error(("unknown subcommand: " + sub).c_str());
}
