#include "call.h"

#include "config/account.h"
#include "config/store.h"
#include "support/errors.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#define DEBUG_MODULE "sosip"
#define DEBUG_LEVEL 7

#include <re.h>
#include <re_dbg.h>
#include "baresip.h"
#include "sip/runtime.h"

namespace {

struct CallState {
    sosip::Account account;
    std::string peer;
    int listen_port = 5060;
    int timeout_ms = 20000;
    int hold_ms = 3000;
    bool registered = false;
    bool established = false;
    bool rtp_established = false;
    bool done = false;
    bool call_started = false;
    sosip::MappedError error;
    struct ua *ua = nullptr;
    struct call *call = nullptr;
    struct tmr timeout_tmr = TMR_INIT;
    struct tmr hold_tmr = TMR_INIT;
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
        "usage: sosip --headless --call --account ID --peer sip:user@host "
        "[--listen-port N] [--timeout-ms N] [--hold-ms N]\n");
    return 2;
}

bool valid_peer(const std::string &peer) {
    if (peer.rfind("sip:", 0) != 0) return false;
    if (peer.find('@') == std::string::npos) return false;
    // "sip:a@one;<sip:two>" would be dialled as two.
    if (peer.find_first_of(" \t\r\n<>\"") != std::string::npos) return false;
    return true;
}

void on_timeout(void *arg) {
    CallState *st = static_cast<CallState *>(arg);
    if (st->done) return;
    st->done = true;
    st->error = sosip::map_timeout(st->timeout_ms);
    std::fprintf(stderr, "error: %s: %s\n",
                 sosip::error_code_name(st->error.code), st->error.message.c_str());
    std::fflush(stderr);
    if (st->ua && st->call && !st->established)
        ua_hangup(st->ua, st->call, 0, NULL);
    re_cancel();
}

void on_hold(void *arg) {
    CallState *st = static_cast<CallState *>(arg);
    if (!st->established || !st->ua || !st->call) return;
    std::printf("hold expired after %d ms, hanging up\n", st->hold_ms);
    std::fflush(stdout);
    ua_hangup(st->ua, st->call, 0, NULL);
    re_cancel();
}

void on_call_event(struct call *call, enum call_event ev, const char *str, void *arg) {
    CallState *st = static_cast<CallState *>(arg);
    (void)call;
    (void)str;
    switch (ev) {
    case CALL_EVENT_ESTABLISHED:
        if (st->done) return;
        std::printf("CALL_EVENT_ESTABLISHED peer=%s\n", st->peer.c_str());
        std::fflush(stdout);
        st->established = true;
        tmr_cancel(&st->timeout_tmr);
        tmr_start(&st->hold_tmr, static_cast<uint64_t>(st->hold_ms), on_hold, st);
        break;
    case CALL_EVENT_CLOSED:
        std::printf("CALL_EVENT_CLOSED peer=%s\n", st->peer.c_str());
        std::fflush(stdout);
        if (!st->established && !st->done) {
            st->done = true;
            st->error = sosip::map_invalid_account("call closed before established");
            tmr_cancel(&st->timeout_tmr);
            tmr_cancel(&st->hold_tmr);
            re_cancel();
        }
        break;
    case CALL_EVENT_RINGING:
        std::printf("CALL_EVENT_RINGING peer=%s\n", st->peer.c_str());
        std::fflush(stdout);
        break;
    case CALL_EVENT_PROGRESS:
        std::printf("CALL_EVENT_PROGRESS peer=%s\n", st->peer.c_str());
        std::fflush(stdout);
        break;
    default:
        break;
    }
}

void dial(CallState *st) {
    int err = ua_connect(st->ua, &st->call, NULL, st->peer.c_str(), VIDMODE_OFF);
    if (err || !st->call) {
        st->done = true;
        st->error = sosip::map_invalid_account("ua_connect failed: " + std::to_string(err));
        std::fprintf(stderr, "error: %s: %s\n", sosip::error_code_name(st->error.code),
                     st->error.message.c_str());
        std::fflush(stderr);
        tmr_cancel(&st->timeout_tmr);
        re_cancel();
        return;
    }
    call_set_handlers(st->call, on_call_event, NULL, st);
    st->call_started = true;
    std::printf("ua_connect to %s ok\n", st->peer.c_str());
    std::fflush(stdout);
}

void on_bevent(enum bevent_ev ev, struct bevent *event, void *arg) {
    CallState *st = static_cast<CallState *>(arg);
    switch (ev) {
    case BEVENT_REGISTERING:
        std::printf("registering %s@%s:%d\n", st->account.login.c_str(),
                    st->account.server.c_str(), st->account.port);
        std::fflush(stdout);
        break;
    case BEVENT_REGISTER_OK:
        if (st->done || st->registered) return;
        st->registered = true;
        std::printf("register ok: %s@%s:%d\n", st->account.login.c_str(),
                    st->account.server.c_str(), st->account.port);
        std::fflush(stdout);
        dial(st);
        break;
    case BEVENT_REGISTER_FAIL: {
        if (st->done) return;
        st->done = true;
        const char *text = bevent_get_text(event);
        st->error = sosip::map_bevent_text(text);
        tmr_cancel(&st->timeout_tmr);
        std::fprintf(stderr, "error: %s: %s\n",
                     sosip::error_code_name(st->error.code), st->error.message.c_str());
        std::fflush(stderr);
        re_cancel();
        break;
    }
    case BEVENT_CALL_RTPESTAB:
        std::printf("BEVENT_CALL_RTPESTAB peer=%s\n", st->peer.c_str());
        std::fflush(stdout);
        st->rtp_established = true;
        break;
    case BEVENT_CALL_CLOSED:
        std::printf("BEVENT_CALL_CLOSED peer=%s\n", st->peer.c_str());
        std::fflush(stdout);
        if (!st->established && !st->done && st->call_started) {
            st->done = true;
            st->error = sosip::map_invalid_account("call closed before established");
            tmr_cancel(&st->timeout_tmr);
            tmr_cancel(&st->hold_tmr);
            re_cancel();
        }
        break;
    case BEVENT_AUDIO_ERROR:
        std::printf("BEVENT_AUDIO_ERROR text=%s\n",
                    bevent_get_text(event) ? bevent_get_text(event) : "(none)");
        std::fflush(stdout);
        break;
    default:
        break;
    }
}

} // namespace

int run_headless_call(int argc, char *argv[]) {
    CallState st;
    std::string account_id;
    bool have_account = false, have_peer = false;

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
        } else if (arg == "--peer") {
            if (!next_value("--peer", st.peer)) return 2;
            have_peer = true;
        } else if (arg == "--listen-port") {
            std::string v; if (!next_value("--listen-port", v)) return 2;
            if (!parse_int(v.c_str(), st.listen_port)) return usage_error("--listen-port must be an integer");
        } else if (arg == "--timeout-ms") {
            std::string v; if (!next_value("--timeout-ms", v)) return 2;
            if (!parse_int(v.c_str(), st.timeout_ms) || st.timeout_ms <= 0)
                return usage_error("--timeout-ms must be a positive integer");
        } else if (arg == "--hold-ms") {
            std::string v; if (!next_value("--hold-ms", v)) return 2;
            if (!parse_int(v.c_str(), st.hold_ms) || st.hold_ms <= 0)
                return usage_error("--hold-ms must be a positive integer");
        } else {
            return usage_error(("unknown argument: " + arg).c_str());
        }
    }
    if (!have_account || !have_peer)
        return usage_error("missing required --account or --peer");
    if (!valid_peer(st.peer))
        return usage_error("--peer must be one sip: URI with '@' and no spaces, quotes or <>");
    if (st.listen_port < 1 || st.listen_port > 65535)
        return usage_error("--listen-port must be in range 1..65535");

    std::string error;
    {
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
    }
    std::printf("call account=%s@%s:%d peer=%s listen_port=%d timeout_ms=%d hold_ms=%d\n",
                st.account.login.c_str(), st.account.server.c_str(), st.account.port,
                st.peer.c_str(), st.listen_port, st.timeout_ms, st.hold_ms);
    std::fflush(stdout);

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
    int err = 0;
    sosip::BaresipRuntime runtime;
    if (!runtime.open({config_buf, true, true, true, false})) {
        std::fprintf(stderr, "error: Unknown: %s\n", runtime.error().c_str());
        goto cleanup;
    }

    {
        std::string aor = "<sip:" + st.account.login + "@" + st.account.server +
                          ":" + std::to_string(st.account.port);
        if (st.account.transport == "tcp")
            aor += ";transport=tcp";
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
    std::printf("re_main returned (registered=%s established=%s rtp_established=%s)\n",
                st.registered ? "yes" : "no", st.established ? "yes" : "no",
                st.rtp_established ? "yes" : "no");
    std::fflush(stdout);

cleanup:
    tmr_cancel(&st.timeout_tmr);
    tmr_cancel(&st.hold_tmr);
    if (!st.established && runtime.ua_ready() && st.ua)
        ua_stop_register(st.ua);
    if (!st.established && runtime.ua_ready())
        ua_stop_all(true);
    if (st.bevent_registered)
        bevent_unregister(on_bevent);
    runtime.close();

    return st.established ? 0 : 1;
}
