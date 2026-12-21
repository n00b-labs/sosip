#include "sip/engine.h"

#include "audio/devices.h"
#include "config/store.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

#define DEBUG_MODULE "sosip"
#define DEBUG_LEVEL 7

#include <re.h>
#include <re_dbg.h>
#include <re_mqueue.h>
#include "baresip.h"

namespace sosip {
namespace {

struct CommandMsg { EngineCommand command; };

enum : int {
    CMD_CALL = 1, CMD_ANSWER, CMD_HANGUP, CMD_MUTE, CMD_DTMF,
    CMD_SET_DEVICE, CMD_SELECT_ACCOUNT, CMD_QUIT,
};

struct EngineState {
    HWND h_ui = nullptr;
    struct mqueue *mq = nullptr;
    struct ua *current_ua = nullptr;
    struct call *current_call = nullptr;
    bool libre_ok = false;
    bool async_ok = false;
    bool conf_ok = false;
    bool baresip_ok = false;
    bool ua_ok = false;
    bool bevent_registered = false;
    volatile bool *quit_requested = nullptr;
};

void post_event(EngineState *st, EngineEvent event) {
    if (!st->h_ui)
        return;
    auto *msg = new EngineEventMessage{std::move(event)};
    if (!PostMessageW(st->h_ui, WM_APP_ENGINE_EVENT, 0, reinterpret_cast<LPARAM>(msg)))
        delete msg;
}

EngineEvent simple_event(EngineEventType type) {
    EngineEvent e;
    e.type = type;
    return e;
}

EngineEvent peer_event(EngineEventType type, const struct call *call) {
    EngineEvent e;
    e.type = type;
    if (call) {
        if (const char *uri = call_peeruri(call))
            e.peer_uri = uri;
        if (const char *name = call_peername(call))
            e.peer_name = name;
    }
    return e;
}

void on_bevent(enum bevent_ev ev, struct bevent *event, void *arg) {
    auto *st = static_cast<EngineState *>(arg);
    switch (ev) {
    case BEVENT_SIPSESS_CONN: {
        if (st->current_ua) {
            if (const struct sip_msg *msg = bevent_get_msg(event))
                (void)ua_accept(st->current_ua, msg);
        }
        break;
    }
    case BEVENT_CALL_INCOMING: {
        struct call *call = bevent_get_call(event);
        if (!call)
            break;
        st->current_call = call;
        post_event(st, peer_event(EngineEventType::IncomingCall, call));
        break;
    }
    case BEVENT_CALL_OUTGOING:
        if (struct call *call = bevent_get_call(event)) {
            st->current_call = call;
            post_event(st, peer_event(EngineEventType::OutgoingCall, call));
        }
        break;
    case BEVENT_CALL_RINGING:
        post_event(st, peer_event(EngineEventType::Ringing, bevent_get_call(event)));
        break;
    case BEVENT_CALL_ANSWERED:
    case BEVENT_CALL_ESTABLISHED:
        post_event(st, peer_event(EngineEventType::Connected, bevent_get_call(event)));
        break;
    case BEVENT_CALL_CLOSED: {
        struct call *call = bevent_get_call(event);
        if (call && call == st->current_call)
            st->current_call = nullptr;
        EngineEvent e = simple_event(EngineEventType::CallClosed);
        if (const char *text = bevent_get_text(event))
            e.text = text;
        post_event(st, std::move(e));
        break;
    }
    case BEVENT_SIPSESS_FAILED: {
        EngineEvent e = simple_event(EngineEventType::CallFailed);
        if (const char *text = bevent_get_text(event))
            e.text = text;
        else
            e.text = "call failed";
        post_event(st, std::move(e));
        break;
    }
    case BEVENT_REGISTERING: {
        EngineEvent e = simple_event(EngineEventType::RegistrationChanged);
        e.registering = true;
        post_event(st, std::move(e));
        break;
    }
    case BEVENT_REGISTER_OK: {
        EngineEvent e = simple_event(EngineEventType::RegistrationChanged);
        e.registered = true;
        e.registering = false;
        post_event(st, std::move(e));
        break;
    }
    case BEVENT_REGISTER_FAIL: {
        EngineEvent e = simple_event(EngineEventType::RegistrationChanged);
        e.registering = false;
        if (const char *text = bevent_get_text(event))
            e.text = text;
        post_event(st, std::move(e));
        break;
    }
    case BEVENT_AUDIO_ERROR: {
        EngineEvent e = simple_event(EngineEventType::EngineError);
        if (const char *text = bevent_get_text(event))
            e.text = text;
        else
            e.text = "audio error";
        post_event(st, std::move(e));
        break;
    }
    default:
        break;
    }
}

void select_account(EngineState *st, const std::string &account_id) {
    AccountStore store;
    std::string error;
    if (!store.load(error)) {
        EngineEvent e = simple_event(EngineEventType::EngineError);
        e.text = "failed to load accounts: " + error;
        post_event(st, std::move(e));
        return;
    }
    const Account *found = store.find_by_id(account_id);
    if (!found) {
        EngineEvent e = simple_event(EngineEventType::EngineError);
        e.text = "no account with id " + account_id;
        post_event(st, std::move(e));
        return;
    }
    Account account = *found;
    if (!validate_account(account, error)) {
        EngineEvent e = simple_event(EngineEventType::EngineError);
        e.text = "invalid account: " + error;
        post_event(st, std::move(e));
        return;
    }

    std::string aor = "<sip:" + account.login + "@" + account.server + ":" +
                      std::to_string(account.port);
    if (account.transport == "tcp")
        aor += ";transport=tcp";
    aor += ">;audio_source=wasapi,default;audio_player=wasapi,default;regint=" +
           std::to_string(account.regint) + ";audio_codecs=pcma,pcmu";

    struct ua *ua = nullptr;
    if (int err = ua_alloc(&ua, aor.c_str()); err || !ua) {
        EngineEvent e = simple_event(EngineEventType::EngineError);
        e.text = "ua_alloc failed: " + std::to_string(err);
        post_event(st, std::move(e));
        return;
    }
    if (struct account *acc = ua_account(ua)) {
        if (!account.audio_source_dev.empty())
            (void)account_set_ausrc_dev(acc, account.audio_source_dev.c_str());
        if (!account.audio_player_dev.empty())
            (void)account_set_auplay_dev(acc, account.audio_player_dev.c_str());
        (void)account_set_auth_user(acc, account.effective_auth_user().c_str());
        (void)account_set_auth_pass(acc, account.password.c_str());
    }
    if (st->current_ua && st->current_ua != ua) {
        ua_stop_register(st->current_ua);
        ua_destroy(st->current_ua);
    }
    st->current_ua = ua;
    if (int err = ua_register(ua); err) {
        EngineEvent e = simple_event(EngineEventType::EngineError);
        e.text = "ua_register failed: " + std::to_string(err);
        post_event(st, std::move(e));
    }
}

void on_command(int id, void *data, void *arg) {
    auto *st = static_cast<EngineState *>(arg);
    auto *msg = static_cast<CommandMsg *>(data);
    if (!msg)
        return;
    EngineCommand cmd = std::move(msg->command);
    delete msg;

    switch (id) {
    case CMD_CALL: {
        if (st->current_call || !st->current_ua) {
            EngineEvent e = simple_event(EngineEventType::CallFailed);
            e.text = st->current_ua ? "a call is already active" : "no account selected";
            post_event(st, std::move(e));
            break;
        }
        struct call *call = nullptr;
        if (int err = ua_connect(st->current_ua, &call, NULL, cmd.text.c_str(), VIDMODE_OFF);
            err || !call) {
            EngineEvent e = simple_event(EngineEventType::CallFailed);
            e.text = "ua_connect failed: " + std::to_string(err);
            post_event(st, std::move(e));
        } else {
            st->current_call = call;
        }
        break;
    }
    case CMD_ANSWER:
        if (st->current_ua && st->current_call)
            (void)ua_answer(st->current_ua, st->current_call, VIDMODE_OFF);
        break;
    case CMD_HANGUP:
        if (st->current_ua && st->current_call) {
            if (cmd.scode == 603)
                ua_hangup(st->current_ua, st->current_call, 603, "Decline");
            else
                ua_hangup(st->current_ua, st->current_call, 0, NULL);
            st->current_call = nullptr;
        }
        break;
    case CMD_MUTE:
        if (st->current_call) {
            if (struct audio *audio = call_audio(st->current_call))
                audio_mute(audio, cmd.muted);
        }
        break;
    case CMD_DTMF:
        if (st->current_call && cmd.digit)
            (void)call_send_digit(st->current_call, cmd.digit);
        break;
    case CMD_SET_DEVICE:
        if (st->current_ua) {
            if (struct account *acc = ua_account(st->current_ua)) {
                const char *dev = cmd.device_id.empty() ? "default" : cmd.device_id.c_str();
                if (cmd.kind == DeviceKind::Source)
                    (void)account_set_ausrc_dev(acc, dev);
                else
                    (void)account_set_auplay_dev(acc, dev);
            }
        }
        break;
    case CMD_SELECT_ACCOUNT:
        if (cmd.text.empty()) {
            // Deselect: drop the current UA so a removed account is no
            // longer registered. Refuse mid-call to avoid tearing down
            // the UA under an active call.
            if (st->current_call) {
                EngineEvent e = simple_event(EngineEventType::EngineError);
                e.text = "cannot deselect account during a call";
                post_event(st, std::move(e));
                break;
            }
            if (st->current_ua) {
                ua_stop_register(st->current_ua);
                ua_destroy(st->current_ua);
                st->current_ua = nullptr;
            }
            EngineEvent e = simple_event(EngineEventType::RegistrationChanged);
            e.registered = false;
            e.registering = false;
            post_event(st, std::move(e));
            break;
        }
        select_account(st, cmd.text);
        break;
    case CMD_QUIT:
        re_cancel();
        break;
    default:
        break;
    }
}

} // namespace

void SipEngine::engine_thread(SipEngine *self) {
    EngineState st;
    st.h_ui = self->h_ui_;
    st.quit_requested = &self->quit_requested_;

    const std::string config_buf =
        "sip_listen 127.0.0.1:5060\n"
        "sip_transports udp\n"
        "audio_source wasapi,default\n"
        "audio_player wasapi,default\n"
        "module g711\n"
        "module wasapi\n"
        "module auconv\n"
        "module auresamp\n"
        "module uuid\n";

    dbg_init(DBG_INFO, DBG_NONE);

    if (int err = libre_init(); err) {
        std::fprintf(stderr, "engine: libre_init failed: %d\n", err);
        return;
    }
    st.libre_ok = true;
    re_thread_async_init(4);
    st.async_ok = true;

    if (int err = conf_configure_buf(reinterpret_cast<const uint8_t *>(config_buf.data()),
                                     config_buf.size())) {
        std::fprintf(stderr, "engine: conf_configure_buf failed: %d\n", err);
        goto cleanup;
    }
    st.conf_ok = true;

    if (int err = baresip_init(conf_config()); err) {
        std::fprintf(stderr, "engine: baresip_init failed: %d\n", err);
        goto cleanup;
    }
    st.baresip_ok = true;

    {
        struct sa sa;
        if (int err = sa_set_str(&sa, "127.0.0.1", 0); err || !baresip_network() ||
            net_add_address(baresip_network(), &sa)) {
            std::fprintf(stderr, "engine: net_add_address(127.0.0.1) failed\n");
            goto cleanup;
        }
    }

    if (int err = ua_init("sosip", true, false, false); err) {
        std::fprintf(stderr, "engine: ua_init failed: %d\n", err);
        goto cleanup;
    }
    st.ua_ok = true;

    if (int err = conf_modules(); err) {
        std::fprintf(stderr, "engine: conf_modules failed: %d\n", err);
        goto cleanup;
    }

    if (int err = mqueue_alloc(&st.mq, on_command, &st); err) {
        std::fprintf(stderr, "engine: mqueue_alloc failed: %d\n", err);
        goto cleanup;
    }
    self->mqueue_ = st.mq;

    if (int err = bevent_register(on_bevent, &st); err) {
        std::fprintf(stderr, "engine: bevent_register failed: %d\n", err);
        goto cleanup;
    }
    st.bevent_registered = true;

    {
        EngineEvent e = simple_event(EngineEventType::DeviceList);
        e.devices = list_wasapi_devices();
        post_event(&st, std::move(e));
    }
    post_event(&st, simple_event(EngineEventType::EngineReady));

    if (!*st.quit_requested)
        (void)re_main(NULL);

cleanup:
    self->mqueue_ = nullptr;
    if (st.ua_ok)
        ua_stop_all(true);
    if (st.ua_ok) {
        if (st.bevent_registered)
            bevent_unregister(on_bevent);
        ua_close();
    }
    // re has no mqueue_free API; the queue is released at process exit.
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
    self->running_ = false;
}

bool SipEngine::start(HWND h_ui) {
    if (thread_.joinable())
        return false;
    h_ui_ = h_ui;
    mqueue_ = nullptr;
    quit_requested_ = false;
    running_ = true;
    try {
        thread_ = std::thread(engine_thread, this);
    } catch (...) {
        running_ = false;
        return false;
    }
    return true;
}

void SipEngine::send(const EngineCommand &command) {
    void *mq = mqueue_;
    if (!running_ || !mq)
        return;
    auto *msg = new CommandMsg{command};
    int id = CMD_QUIT;
    switch (command.type) {
    case EngineCommandType::Call: id = CMD_CALL; break;
    case EngineCommandType::Answer: id = CMD_ANSWER; break;
    case EngineCommandType::Hangup: id = CMD_HANGUP; break;
    case EngineCommandType::Mute: id = CMD_MUTE; break;
    case EngineCommandType::Dtmf: id = CMD_DTMF; break;
    case EngineCommandType::SetDevice: id = CMD_SET_DEVICE; break;
    case EngineCommandType::SelectAccount: id = CMD_SELECT_ACCOUNT; break;
    case EngineCommandType::Quit: id = CMD_QUIT; break;
    }
    if (mqueue_push(static_cast<struct mqueue *>(mq), id, msg) != 0)
        delete msg;
}

void SipEngine::stop() {
    if (!thread_.joinable())
        return;
    if (mqueue_) {
        auto *msg = new CommandMsg{};
        msg->command.type = EngineCommandType::Quit;
        if (mqueue_push(static_cast<struct mqueue *>(mqueue_), CMD_QUIT, msg) != 0)
            delete msg;
    } else {
        quit_requested_ = true;
    }
    thread_.join();
    mqueue_ = nullptr;
    running_ = false;
}

} // namespace sosip
