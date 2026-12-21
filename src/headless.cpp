#include "headless.h"

#include "audio/devices.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#define DEBUG_MODULE "sosip"
#define DEBUG_LEVEL 7

#include <re.h>
#include <re_dbg.h>
#include "baresip.h"

namespace {

struct HeadlessState {
    bool caller = false;
    int port = 0;
    std::string peer;
    int timeout_ms = 10000;
    std::string audio = "wasapi";
    std::string audio_source; // WASAPI device ID; empty = default
    std::string audio_player; // WASAPI device ID; empty = default
    std::string eff_source = "default"; // validated, after conf_modules
    std::string eff_player = "default"; // validated, after conf_modules

    struct ua *ua = nullptr;
    struct call *call = nullptr;
    bool established = false;
    bool rtp_established = false;
    bool done = false;

    struct tmr timeout_tmr = TMR_INIT;
    struct tmr hold_tmr = TMR_INIT;
    bool timeout_started = false;
    bool hold_started = false;

    bool libre_ok = false;
    bool async_ok = false;
    bool conf_ok = false;
    bool baresip_ok = false;
    bool ua_ok = false;
};

const char *prefix(const HeadlessState &st) {
    return st.caller ? "[caller]" : "[callee]";
}

void log_state(const HeadlessState &st, const char *fmt, ...) {
    std::printf("%s ", prefix(st));
    va_list ap;
    va_start(ap, fmt);
    std::vprintf(fmt, ap);
    va_end(ap);
    std::printf("\n");
    std::fflush(stdout);
}

void schedule_hold(HeadlessState *st) {
    if (st->done || st->hold_started)
        return;
    st->hold_started = true;
    // Brief hold so RTP can flow before hanging up.
    tmr_start(&st->hold_tmr, 1500, [](void *arg) {
        HeadlessState *s = static_cast<HeadlessState *>(arg);
        log_state(*s, "hold expired, hanging up");
        if (s->ua && s->call)
            ua_hangup(s->ua, s->call, 0, NULL);
        re_cancel();
    }, st);
}

void on_timeout(void *arg) {
    HeadlessState *st = static_cast<HeadlessState *>(arg);
    if (st->done)
        return;
    st->done = true;
    log_state(*st, "timeout after %d ms (established=%s rtp_established=%s)",
              st->timeout_ms, st->established ? "yes" : "no",
              st->rtp_established ? "yes" : "no");
    if (st->ua && st->call && !st->established)
        ua_hangup(st->ua, st->call, 0, NULL);
    re_cancel();
}

void on_call_event(struct call *call, enum call_event ev, const char *str, void *arg) {
    HeadlessState *st = static_cast<HeadlessState *>(arg);
    (void)call;
    (void)str;
    switch (ev) {
    case CALL_EVENT_ESTABLISHED:
        log_state(*st, "CALL_EVENT_ESTABLISHED");
        st->established = true;
        tmr_cancel(&st->timeout_tmr);
        schedule_hold(st);
        break;
    case CALL_EVENT_CLOSED:
        log_state(*st, "CALL_EVENT_CLOSED");
        if (!st->established && !st->done) {
            st->done = true;
            tmr_cancel(&st->hold_tmr);
            re_cancel();
        }
        break;
    case CALL_EVENT_RINGING:
        log_state(*st, "CALL_EVENT_RINGING");
        break;
    case CALL_EVENT_PROGRESS:
        log_state(*st, "CALL_EVENT_PROGRESS");
        break;
    default:
        break;
    }
}

void on_bevent(enum bevent_ev ev, struct bevent *event, void *arg) {
    HeadlessState *st = static_cast<HeadlessState *>(arg);
    switch (ev) {
    case BEVENT_SIPSESS_CONN: {
        if (!st->caller && st->ua) {
            const struct sip_msg *msg = bevent_get_msg(event);
            log_state(*st, "BEVENT_SIPSESS_CONN");
            if (msg) {
                int err = ua_accept(st->ua, msg);
                log_state(*st, "ua_accept returned %d", err);
            }
        }
        break;
    }
    case BEVENT_CALL_INCOMING: {
        if (!st->caller) {
            struct call *call = bevent_get_call(event);
            log_state(*st, "BEVENT_CALL_INCOMING");
            if (call && st->ua) {
                st->call = call;
                call_set_handlers(call, on_call_event, NULL, st);
                int err = ua_answer(st->ua, call, VIDMODE_OFF);
                log_state(*st, "ua_answer returned %d", err);
            }
        }
        break;
    }
    case BEVENT_CALL_ESTABLISHED:
        log_state(*st, "BEVENT_CALL_ESTABLISHED");
        st->established = true;
        tmr_cancel(&st->timeout_tmr);
        schedule_hold(st);
        break;
    case BEVENT_CALL_RTPESTAB:
        log_state(*st, "BEVENT_CALL_RTPESTAB");
        st->rtp_established = true;
        break;
    case BEVENT_AUDIO_ERROR:
        log_state(*st, "BEVENT_AUDIO_ERROR text=%s",
                  bevent_get_text(event) ? bevent_get_text(event) : "(none)");
        break;
    case BEVENT_CALL_CLOSED:
        log_state(*st, "BEVENT_CALL_CLOSED");
        if (!st->established && !st->done) {
            st->done = true;
            tmr_cancel(&st->hold_tmr);
            re_cancel();
        }
        break;
    default:
        break;
    }
}

bool parse_int(const char *text, int &out) {
    if (!text || !*text)
        return false;
    char *end = nullptr;
    long value = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || value < 0 || value > 1000000)
        return false;
    out = static_cast<int>(value);
    return true;
}

// Peer must be exactly sip:<user>@127.0.0.1:<5060|5061>, not our own port.
bool valid_peer(const std::string &peer, int own_port) {
    const std::string head = "sip:";
    if (peer.rfind(head, 0) != 0)
        return false;
    const std::string rest = peer.substr(head.size());
    const auto at = rest.find('@');
    if (at == std::string::npos || at == 0)
        return false;
    const std::string hostport = rest.substr(at + 1);
    const auto colon = hostport.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= hostport.size())
        return false;
    if (hostport.substr(0, colon) != "127.0.0.1")
        return false;
    int port = 0;
    if (!parse_int(hostport.substr(colon + 1).c_str(), port))
        return false;
    return (port == 5060 || port == 5061) && port != own_port;
}

int usage_error(const char *message) {
    std::fprintf(stderr, "error: %s\n", message);
    std::fprintf(stderr,
        "usage: sosip --headless --role caller|callee --port 5060|5061 "
        "--peer sip:<user>@127.0.0.1:<5060|5061> [--timeout-ms N] "
        "[--audio wasapi|ausine] [--audio-source ID] [--audio-player ID]\n");
    return 2;
}

} // namespace

int run_headless(int argc, char *argv[]) {
    HeadlessState st;
    bool have_role = false, have_port = false, have_peer = false;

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
        if (arg == "--role") {
            std::string v;
            if (!next_value("--role", v))
                return 2;
            if (v == "caller") {
                st.caller = true;
                have_role = true;
            } else if (v == "callee") {
                st.caller = false;
                have_role = true;
            } else {
                return usage_error("--role must be 'caller' or 'callee'");
            }
        } else if (arg == "--port") {
            std::string v;
            if (!next_value("--port", v))
                return 2;
            if (!parse_int(v.c_str(), st.port) || (st.port != 5060 && st.port != 5061))
                return usage_error("--port must be 5060 or 5061");
            have_port = true;
        } else if (arg == "--peer") {
            if (!next_value("--peer", st.peer))
                return 2;
            have_peer = true;
        } else if (arg == "--timeout-ms") {
            std::string v;
            if (!next_value("--timeout-ms", v))
                return 2;
            if (!parse_int(v.c_str(), st.timeout_ms) || st.timeout_ms <= 0)
                return usage_error("--timeout-ms must be a positive integer");
        } else if (arg == "--audio") {
            if (!next_value("--audio", st.audio))
                return 2;
            if (st.audio != "wasapi" && st.audio != "ausine")
                return usage_error("--audio must be 'wasapi' or 'ausine'");
        } else if (arg == "--audio-source") {
            if (!next_value("--audio-source", st.audio_source))
                return 2;
            if (st.audio_source.empty())
                return usage_error("--audio-source requires a device ID");
        } else if (arg == "--audio-player") {
            if (!next_value("--audio-player", st.audio_player))
                return 2;
            if (st.audio_player.empty())
                return usage_error("--audio-player requires a device ID");
        } else {
            return usage_error(("unknown argument: " + arg).c_str());
        }
    }
    if (!have_role || !have_port || !have_peer)
        return usage_error("missing required --role, --port or --peer");
    if (!valid_peer(st.peer, st.port))
        return usage_error("--peer must be sip:<user>@127.0.0.1:5060 or "
                           "sip:<user>@127.0.0.1:5061 (not this process's port)");
    if (st.audio == "ausine" && (!st.audio_source.empty() || !st.audio_player.empty()))
        return usage_error("--audio-source and --audio-player require --audio wasapi");

    log_state(st, "starting role=%s port=%d peer=%s timeout_ms=%d audio=%s audio_source=%s audio_player=%s",
              st.caller ? "caller" : "callee", st.port, st.peer.c_str(),
              st.timeout_ms, st.audio.c_str(),
              st.audio_source.empty() ? "default" : st.audio_source.c_str(),
              st.audio_player.empty() ? "default" : st.audio_player.c_str());

    int err = 0;
    const bool ausine = st.audio == "ausine";

    // In-memory config only; sip_listen binds 127.0.0.1 only.
    const std::string source = ausine ? "ausine,400"
        : "wasapi," + (st.audio_source.empty() ? std::string("default") : st.audio_source);
    const std::string player = "wasapi," + (st.audio_player.empty() ? std::string("default") : st.audio_player);
    std::string config_buf =
        "sip_listen 127.0.0.1:" + std::to_string(st.port) + "\n"
        "sip_transports udp\n"
        "audio_source " + source + "\n"
        "audio_player " + player + "\n"
        "module g711\n"
        "module wasapi\n";
    if (ausine)
        config_buf += "module ausine\n";
    config_buf +=
        "module auconv\n"
        "module auresamp\n"
        "module uuid\n";

    dbg_init(DBG_INFO, DBG_NONE);

    err = libre_init();
    if (err) {
        log_state(st, "libre_init failed: %d", err);
        return 1;
    }
    st.libre_ok = true;

    re_thread_async_init(4);
    st.async_ok = true;

    err = conf_configure_buf(reinterpret_cast<const uint8_t *>(config_buf.data()),
                             config_buf.size());
    if (err) {
        log_state(st, "conf_configure_buf failed: %d", err);
        goto cleanup;
    }
    st.conf_ok = true;

    err = baresip_init(conf_config());
    if (err) {
        log_state(st, "baresip_init failed: %d", err);
        goto cleanup;
    }
    st.baresip_ok = true;

    {
        struct sa sa;
        err = sa_set_str(&sa, "127.0.0.1", 0);
        if (err || !baresip_network() || net_add_address(baresip_network(), &sa)) {
            log_state(st, "net_add_address(127.0.0.1) failed");
            goto cleanup;
        }
    }

    err = ua_init("sosip", true, false, false);
    if (err) {
        log_state(st, "ua_init failed: %d", err);
        goto cleanup;
    }
    st.ua_ok = true;

    err = conf_modules();
    if (err) {
        log_state(st, "conf_modules failed: %d", err);
        goto cleanup;
    }

    // Validate requested WASAPI IDs against the enumerated devices: an
    // unknown ID does not fail a call by itself, so fall back loudly.
    // Effective IDs are applied per-account below, after ua_alloc.
    st.eff_source = st.audio_source.empty() ? "default" : st.audio_source;
    st.eff_player = st.audio_player.empty() ? "default" : st.audio_player;
    if (!ausine && st.eff_source != "default" &&
        !sosip::is_known_device(st.eff_source, sosip::DeviceKind::Source)) {
        log_state(st, "WARNING: unknown audio device %s for --audio-source, falling back to default",
                  st.eff_source.c_str());
        st.eff_source = "default";
    }
    if (st.eff_player != "default" &&
        !sosip::is_known_device(st.eff_player, sosip::DeviceKind::Player)) {
        log_state(st, "WARNING: unknown audio device %s for --audio-player, falling back to default",
                  st.eff_player.c_str());
        st.eff_player = "default";
    }

    {
        std::string aor = "<sip:" + std::string(st.caller ? "alice" : "bob") +
                          "@127.0.0.1:" + std::to_string(st.port) + ">";
        if (!ausine)
            aor += ";audio_source=wasapi,default;audio_player=wasapi,default";
        aor += ";regint=0;audio_codecs=pcma,pcmu";
        err = ua_alloc(&st.ua, aor.c_str());
        if (err || !st.ua) {
            log_state(st, "ua_alloc failed: %d", err);
            goto cleanup;
        }
        log_state(st, "ua_alloc ok: %s", aor.c_str());
        if (!ausine && st.ua) {
            if (auto *acc = ua_account(st.ua)) {
                if (int e = account_set_ausrc_dev(acc, st.eff_source.c_str()))
                    log_state(st, "WARNING: account_set_ausrc_dev(%s) failed: %d",
                              st.eff_source.c_str(), e);
                if (int e = account_set_auplay_dev(acc, st.eff_player.c_str()))
                    log_state(st, "WARNING: account_set_auplay_dev(%s) failed: %d",
                              st.eff_player.c_str(), e);
            }
        }
    }

    err = bevent_register(on_bevent, &st);
    if (err) {
        log_state(st, "bevent_register failed: %d", err);
        goto cleanup;
    }
    log_state(st, "bevent_register ok");

    if (st.caller) {
        err = ua_connect(st.ua, &st.call, NULL, st.peer.c_str(), VIDMODE_OFF);
        if (err || !st.call) {
            log_state(st, "ua_connect to %s failed: %d",
                      st.peer.c_str(), err);
        } else {
            call_set_handlers(st.call, on_call_event, NULL, &st);
            log_state(st, "ua_connect to %s ok", st.peer.c_str());
        }
    } else {
        log_state(st, "waiting for incoming call");
    }

    tmr_start(&st.timeout_tmr, static_cast<uint64_t>(st.timeout_ms), on_timeout, &st);
    st.timeout_started = true;

    err = re_main(NULL);
    log_state(st, "re_main returned %d (established=%s rtp_established=%s)",
              err, st.established ? "yes" : "no",
              st.rtp_established ? "yes" : "no");

cleanup:
    tmr_cancel(&st.timeout_tmr);
    tmr_cancel(&st.hold_tmr);
    if (!st.established && st.ua_ok)
        ua_stop_all(true);
    if (st.ua_ok) {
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

    if (!st.established) {
        log_state(st, "FAIL: call did not reach ESTABLISHED");
        return 1;
    }
    log_state(st, "PASS: call reached ESTABLISHED (rtp_established=%s)",
              st.rtp_established ? "yes" : "no");
    return 0;
}
