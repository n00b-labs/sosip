#include "register.h"

#include "config/account.h"
#include "config/store.h"
#include "support/errors.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#define DEBUG_MODULE "sosip"
#define DEBUG_LEVEL 7

#include <re.h>
#include <re_dbg.h>
#include "baresip.h"

namespace {

struct RegisterState {
    sosip::Account account;
    int listen_port = 5060;
    int timeout_ms = 10000;
    bool done = false;
    bool ok = false;
    sosip::MappedError error;
    struct ua *ua = nullptr;
    struct tmr timeout_tmr = TMR_INIT;
    bool libre_ok = false;
    bool async_ok = false;
    bool conf_ok = false;
    bool baresip_ok = false;
    bool ua_ok = false;
    bool bevent_registered = false;
};

bool parse_int(const char *text, int &out) {
    if (!text || !*text) return false;
    char *end = nullptr;
    long v = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || v < 0 || v > 1000000) return false;
    out = static_cast<int>(v);
    return true;
}

int usage_error(const char *message) {
    std::fprintf(stderr, "error: %s\n", message);
    std::fprintf(stderr,
        "usage: sosip --headless --register --account ID [--listen-port N] "
        "[--timeout-ms N]\n"
        "       sosip --headless --register --server HOST --port N --login U "
        "[--auth-user U] [--transport udp|tcp] [--regint N] --password-stdin "
        "[--listen-port N] [--timeout-ms N]\n");
    return 2;
}

bool read_password_stdin(std::string &out) {
    std::string line;
    if (!std::getline(std::cin, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    out = line;
    return true;
}

void on_timeout(void *arg) {
    RegisterState *st = static_cast<RegisterState *>(arg);
    if (st->done) return;
    st->done = true;
    st->ok = false;
    st->error = sosip::map_timeout(st->timeout_ms);
    std::fprintf(stderr, "error: %s: %s\n",
                 sosip::error_code_name(st->error.code), st->error.message.c_str());
    std::fflush(stderr);
    re_cancel();
}

void on_bevent(enum bevent_ev ev, struct bevent *event, void *arg) {
    RegisterState *st = static_cast<RegisterState *>(arg);
    switch (ev) {
    case BEVENT_REGISTERING:
        std::printf("registering %s@%s:%d\n", st->account.login.c_str(),
                    st->account.server.c_str(), st->account.port);
        std::fflush(stdout);
        break;
    case BEVENT_REGISTER_OK:
        if (st->done) return;
        st->done = true;
        st->ok = true;
        tmr_cancel(&st->timeout_tmr);
        std::printf("register ok: %s@%s:%d\n", st->account.login.c_str(),
                    st->account.server.c_str(), st->account.port);
        std::fflush(stdout);
        re_cancel();
        break;
    case BEVENT_REGISTER_FAIL: {
        if (st->done) return;
        st->done = true;
        st->ok = false;
        const char *text = bevent_get_text(event);
        st->error = sosip::map_bevent_text(text);
        tmr_cancel(&st->timeout_tmr);
        std::fprintf(stderr, "error: %s: %s\n",
                     sosip::error_code_name(st->error.code),
                     st->error.message.c_str());
        std::fflush(stderr);
        re_cancel();
        break;
    }
    default:
        break;
    }
}

} // namespace

int run_register(int argc, char *argv[]) {
    RegisterState st;
    std::string account_id;
    bool have_account = false, have_server = false, have_port = false,
         have_login = false, have_password_stdin = false;

    for (int i = 0; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next_value = [&](const char *name, std::string &out) -> bool {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s requires a value\n", name);
                return false;
            }
            out = argv[++i];
            return true;
        };
        if (arg == "--account") {
            if (!next_value("--account", account_id)) return 2;
            have_account = true;
        } else if (arg == "--server") {
            if (!next_value("--server", st.account.server)) return 2;
            have_server = true;
        } else if (arg == "--port") {
            std::string v; if (!next_value("--port", v)) return 2;
            if (!parse_int(v.c_str(), st.account.port)) return usage_error("--port must be an integer");
            have_port = true;
        } else if (arg == "--login") {
            if (!next_value("--login", st.account.login)) return 2;
            have_login = true;
        } else if (arg == "--auth-user") {
            if (!next_value("--auth-user", st.account.auth_user)) return 2;
        } else if (arg == "--transport") {
            if (!next_value("--transport", st.account.transport)) return 2;
        } else if (arg == "--regint") {
            std::string v; if (!next_value("--regint", v)) return 2;
            if (!parse_int(v.c_str(), st.account.regint)) return usage_error("--regint must be an integer");
        } else if (arg == "--listen-port") {
            std::string v; if (!next_value("--listen-port", v)) return 2;
            if (!parse_int(v.c_str(), st.listen_port)) return usage_error("--listen-port must be an integer");
        } else if (arg == "--timeout-ms") {
            std::string v; if (!next_value("--timeout-ms", v)) return 2;
            if (!parse_int(v.c_str(), st.timeout_ms) || st.timeout_ms <= 0)
                return usage_error("--timeout-ms must be a positive integer");
        } else if (arg == "--password-stdin") {
            have_password_stdin = true;
        } else {
            return usage_error(("unknown argument: " + arg).c_str());
        }
    }

    std::string error;
    if (have_account) {
        if (have_server || have_port || have_login || have_password_stdin)
            return usage_error("--account cannot be combined with inline account flags");
        sosip::AccountStore store;
        if (!store.load(error)) {
            std::fprintf(stderr, "error: InvalidAccount: %s\n", error.c_str());
            return 1;
        }
        const sosip::Account *found = store.find_by_id(account_id);
        if (!found) {
            std::fprintf(stderr, "error: InvalidAccount: no account with id %s\n", account_id.c_str());
            return 1;
        }
        st.account = *found;
        if (!sosip::validate_account(st.account, error)) {
            std::fprintf(stderr, "error: InvalidAccount: %s\n", error.c_str());
            return 1;
        }
    } else {
        if (!have_server || !have_port || !have_login)
            return usage_error("inline registration requires --server, --port and --login");
        if (!have_password_stdin)
            return usage_error("inline registration requires --password-stdin");
        st.account.id = "inline";
        if (!read_password_stdin(st.account.password))
            return usage_error("password required on stdin");
        if (!sosip::validate_account(st.account, error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 2;
        }
    }
    if (st.listen_port < 1 || st.listen_port > 65535)
        return usage_error("--listen-port must be in range 1..65535");

    // In-memory config only; sip_listen binds 127.0.0.1 only.
    char config_buf[1024];
    std::snprintf(config_buf, sizeof(config_buf),
        "sip_listen 127.0.0.1:%d\n"
        "sip_transports %s\n"
        "audio_source wasapi,default\n"
        "audio_player wasapi,default\n"
        "module g711\n"
        "module wasapi\n"
        "module auconv\n"
        "module auresamp\n"
        "module uuid\n",
        st.listen_port, st.account.transport.c_str());

    dbg_init(DBG_INFO, DBG_NONE);
    int err = libre_init();
    if (err) {
        std::fprintf(stderr, "error: Unknown: libre_init failed: %d\n", err);
        return 1;
    }
    st.libre_ok = true;
    re_thread_async_init(4);
    st.async_ok = true;

    err = conf_configure_buf(reinterpret_cast<const uint8_t *>(config_buf),
                             std::strlen(config_buf));
    if (err) {
        std::fprintf(stderr, "error: Unknown: conf_configure_buf failed: %d\n", err);
        goto cleanup;
    }
    st.conf_ok = true;

    err = baresip_init(conf_config());
    if (err) {
        std::fprintf(stderr, "error: Unknown: baresip_init failed: %d\n", err);
        goto cleanup;
    }
    st.baresip_ok = true;

    {
        struct sa sa;
        err = sa_set_str(&sa, "127.0.0.1", 0);
        if (err || !baresip_network() || net_add_address(baresip_network(), &sa)) {
            std::fprintf(stderr, "error: Unknown: net_add_address(127.0.0.1) failed\n");
            goto cleanup;
        }
    }

    err = ua_init("sosip", true, false, false);
    if (err) {
        std::fprintf(stderr, "error: Unknown: ua_init failed: %d\n", err);
        goto cleanup;
    }
    st.ua_ok = true;

    err = conf_modules();
    if (err) {
        std::fprintf(stderr, "error: Unknown: conf_modules failed: %d\n", err);
        goto cleanup;
    }

    {
        std::string aor = "<sip:" + st.account.login + "@" + st.account.server +
                          ":" + std::to_string(st.account.port);
        if (st.account.transport == "tcp")
            aor += ";transport=tcp";
        // Audio device params must be present in the AOR for the
        // account_set_*_dev setters below to take effect.
        aor += ">;audio_source=wasapi,default;audio_player=wasapi,default"
               ";regint=" + std::to_string(st.account.regint) +
               ";audio_codecs=pcma,pcmu";
        err = ua_alloc(&st.ua, aor.c_str());
        if (err || !st.ua) {
            auto mapped = sosip::map_invalid_account("ua_alloc failed: " + std::to_string(err));
            std::fprintf(stderr, "error: %s: %s\n", sosip::error_code_name(mapped.code),
                         mapped.message.c_str());
            st.error = mapped;
            goto cleanup;
        }
    }

    if (st.ua) {
        struct account *acc = ua_account(st.ua);
        if (!acc) {
            auto mapped = sosip::map_invalid_account("no account for ua");
            std::fprintf(stderr, "error: %s: %s\n", sosip::error_code_name(mapped.code),
                         mapped.message.c_str());
            st.error = mapped;
            goto cleanup;
        }
        // Persisted device choices override the AOR defaults; empty
        // fields leave the default device in place.
        if (!st.account.audio_source_dev.empty()) {
            if (int e = account_set_ausrc_dev(acc, st.account.audio_source_dev.c_str()))
                std::fprintf(stderr, "WARNING: account_set_ausrc_dev(%s) failed: %d\n",
                             st.account.audio_source_dev.c_str(), e);
        }
        if (!st.account.audio_player_dev.empty()) {
            if (int e = account_set_auplay_dev(acc, st.account.audio_player_dev.c_str()))
                std::fprintf(stderr, "WARNING: account_set_auplay_dev(%s) failed: %d\n",
                             st.account.audio_player_dev.c_str(), e);
        }
        err = account_set_auth_user(acc, st.account.effective_auth_user().c_str());
        if (!err)
            err = account_set_auth_pass(acc, st.account.password.c_str());
        if (err) {
            auto mapped = sosip::map_invalid_account("setting auth credentials failed");
            std::fprintf(stderr, "error: %s: %s\n", sosip::error_code_name(mapped.code),
                         mapped.message.c_str());
            st.error = mapped;
            goto cleanup;
        }
    }

    err = bevent_register(on_bevent, &st);
    if (err) {
        std::fprintf(stderr, "error: Unknown: bevent_register failed: %d\n", err);
        goto cleanup;
    }
    st.bevent_registered = true;

    err = ua_register(st.ua);
    if (err) {
        auto mapped = sosip::map_invalid_account("ua_register failed: " + std::to_string(err));
        std::fprintf(stderr, "error: %s: %s\n", sosip::error_code_name(mapped.code),
                     mapped.message.c_str());
        st.error = mapped;
        goto cleanup;
    }

    tmr_start(&st.timeout_tmr, static_cast<uint64_t>(st.timeout_ms), on_timeout, &st);
    err = re_main(NULL);
    (void)err;

cleanup:
    tmr_cancel(&st.timeout_tmr);
    if (!st.ok && st.ua_ok && st.ua)
        ua_stop_register(st.ua);
    if (!st.ok && st.ua_ok)
        ua_stop_all(true);
    if (st.ua_ok) {
        if (st.bevent_registered)
            bevent_unregister(on_bevent);
        ua_close();
    }
    module_app_unload();
    if (st.conf_ok)
        conf_close();
    if (st.baresip_ok)
        baresip_close();
    mod_close();
    if (st.async_ok)
        re_thread_async_close();
    if (st.libre_ok)
        libre_close();

    return st.ok ? 0 : 1;
}
