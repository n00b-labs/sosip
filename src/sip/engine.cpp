#include "sip/engine.h"

#include "audio/devices.h"
#include "config/store.h"
#include "core/call_tones.h"
#include "core/history.h"
#include "core/recording.h"
#include "sip/call_recorder.h"
#include "sip/runtime.h"
#include "sip/tone_player.h"
#include "support/text.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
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

// The only mqueue message: "commands are waiting in SipEngine::pending_".
// Commands themselves never travel through the mqueue, so nothing is
// leaked when the queue is freed with messages still in its pipe.
constexpr int kWake = 1;

// How long to wait for the sound the server promised before our own ringing.
constexpr uint64_t kRingbackDelayMs = 500;
// How often a tone played once is asked whether it is over.
constexpr uint64_t kToneEndCheckMs = 200;
// A hold the other side cannot be told about yet (the previous one is not
// answered) is offered again this often, for as long as a SIP request may take.
constexpr uint64_t kHoldRetryMs = 300;
constexpr int kHoldRetries = 32000 / 300;

struct EngineState {
    SipEngine *engine = nullptr;
    HWND h_ui = nullptr;
    struct mqueue *mq = nullptr;
    struct ua *current_ua = nullptr;
    struct ua *direct_ua = nullptr;   // the same account without its password, see call_ua()
    Account account;                  // the account of current_ua
    bool incoming_from_server = false; // origin of the INVITE being accepted
    struct call *current_call = nullptr;
    bool bevent_registered = false;
    bool closing_local = false; // inside ua_hangup called by this engine
    bool dnd = false;           // refuse incoming calls (480) before a call exists
    CallTones tones;
    bool call_sounds = true;
    std::string sounds_device;  // empty = the account's speaker
    bool early_player = false;  // the current call still plays on sounds_device
    TonePlayer player;
    struct tmr tone_tmr = {}; // the delayed ringing, or the end of a tone played once
    bool auto_record = false;
    std::string record_dir;
    std::string record_fallback_dir;
    bool auto_record_done = false; // decided for this call: a pause by hand is final
    struct tmr hold_tmr = {};
    int hold_retries = 0;
    HoldMusic hold_music;
    bool playing_music = false; // the current call is held with music
    TonePlayer listen_player;   // the same music, played to the user
    bool listening = false;
    struct tmr listen_tmr = {};
};

std::string pl_string(const struct pl &pl) {
    return pl.p && pl.l ? std::string(pl.p, pl.l) : std::string();
}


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

void post_notice(EngineState *st, std::string text) {
    EngineEvent e = simple_event(EngineEventType::Notice);
    e.text = std::move(text);
    post_event(st, std::move(e));
}

void post_recording(EngineState *st, bool recording, std::string text) {
    EngineEvent e = simple_event(EngineEventType::RecordingChanged);
    e.recording = recording;
    e.text = std::move(text);
    post_event(st, std::move(e));
}

// A new call is not on hold.
void begin_call_extras(EngineState *st) {
    st->auto_record_done = false;
    st->playing_music = false;
    call_recorder_hold(false);
    call_filter_music(nullptr);
}

// The call is over: its recording ends with it. The filter stays as it is: at
// the end of the program a held call may still send a moment of sound.
void end_call_extras(EngineState *st) {
    tmr_cancel(&st->hold_tmr);
    FinishedRecording finished;
    const bool recorded = call_recorder_stop(finished);
    if (!recorded)
        return;
    if (!finished.complete)
        post_notice(st, "The recording is not complete: the disk did not take all of it");
    EngineEvent e = simple_event(EngineEventType::RecordingSaved);
    e.text = finished.path.empty() ? std::string() : path_to_utf8(finished.path);
    e.seconds = finished.seconds;
    post_event(st, std::move(e));
}

// An event carrying a stable error code: mapped from baresip text (SIP
// status or errno string) when there is one, else the fallback message.
EngineEvent error_event(EngineEventType type, const char *text, const char *fallback) {
    EngineEvent e = simple_event(type);
    if (text && *text) {
        const MappedError mapped = map_bevent_text(text);
        e.code = mapped.code == ErrorCode::Ok ? ErrorCode::Unknown : mapped.code;
        e.text = mapped.message;
    } else {
        e.code = ErrorCode::Unknown;
        e.text = fallback;
    }
    return e;
}

EngineEvent engine_error(ErrorCode code, std::string text, bool fatal = false) {
    EngineEvent e = simple_event(EngineEventType::EngineError);
    e.code = code;
    e.text = std::move(text);
    e.fatal = fatal;
    return e;
}

EngineEvent peer_event(EngineEventType type, const struct call *call) {
    EngineEvent e;
    e.type = type;
    if (call) {
        if (const char *uri = call_peeruri(call))
            e.peer_uri = clean_line(uri, kMaxPeerText);
        if (const char *name = call_peername(call))
            e.peer_name = clean_line(name, kMaxPeerText);
    }
    return e;
}

// One file per call: the first start makes it, later ones go on in it.
void start_recording(EngineState *st) {
    if (call_recorder_active()) {
        call_recorder_pause(false);
        post_recording(st, true, "Recording goes on");
        return;
    }
    const char *uri = call_peeruri(st->current_call);
    const std::string name = recording_file_name(static_cast<long long>(std::time(nullptr)),
                                                 dial_string_for(uri ? uri : "", st->account.server));
    std::string error = "no folder for recordings";
    for (const std::string &dir : {st->record_dir, st->record_fallback_dir}) {
        if (dir.empty())
            continue;
        std::filesystem::path file = path_from_utf8(dir) / name;
        std::string why;
        if (call_recorder_start(file, why)) {
            if (dir != st->record_dir)
                post_notice(st, "The folder for recordings takes no file (" + error + "): the default one is used");
            post_recording(st, true, "Recording: " + path_to_utf8(file));
            return;
        }
        error = why;
        if (dir == st->record_fallback_dir)
            break;
    }
    post_event(st, engine_error(ErrorCode::Unknown, "the call is not recorded: " + error));
}

void on_hold_timer(void *arg);

// offered: call_modify could send its offer. While the last one is still open
// it sends nothing and reports no error.
void check_hold_offer(EngineState *st, bool offered, int err) {
    if (!offered && st->hold_retries-- > 0)
        tmr_start(&st->hold_tmr, kHoldRetryMs, on_hold_timer, st);
    else if (!offered || err)
        post_notice(st, "The other side was not told about the hold: " +
                            (offered ? map_errno(err).message : std::string("it did not answer the last change")));
}

void on_hold_timer(void *arg) {
    auto *st = static_cast<EngineState *>(arg);
    if (!st->current_call)
        return;
    const bool offered = call_refresh_allowed(st->current_call);
    check_hold_offer(st, offered, offered ? call_modify(st->current_call) : 0);
}

// With music the server is not told: many servers would play their own
// instead. For it the call simply goes on.
void set_hold(EngineState *st, bool hold) {
    struct call *call = st->current_call;
    if ((call_is_onhold(call) || st->playing_music) == hold)
        return;
    bool offered = true;
    int err = 0;
    if (hold ? st->hold_music != nullptr : st->playing_music) {
        st->playing_music = hold;
        call_filter_music(hold ? st->hold_music : nullptr);
    } else {
        tmr_cancel(&st->hold_tmr);
        st->hold_retries = kHoldRetries;
        offered = call_refresh_allowed(call);
        err = call_hold(call, hold);
    }
    call_recorder_hold(hold);
    EngineEvent e = simple_event(EngineEventType::HoldChanged);
    e.on_hold = hold;
    post_event(st, std::move(e));
    check_hold_offer(st, offered, err);
}

void stop_tone(EngineState *st) {
    tmr_cancel(&st->tone_tmr);
    st->player.stop();
}

void on_tone_end_timer(void *arg) {
    auto *st = static_cast<EngineState *>(arg);
    if (st->player.finished())
        st->player.stop();
    else
        tmr_start(&st->tone_tmr, kToneEndCheckMs, on_tone_end_timer, st);
}

// Where the call sounds go: their own device, else the account's speaker.
const std::string &sounds_device(const EngineState *st) {
    return st->sounds_device.empty() ? st->account.audio_player_dev : st->sounds_device;
}

// Until the answer the server's sound is ringing or an announcement: it goes
// where the call sounds go. Called before baresip opens the call's player,
// so this only names the device.
void early_sound_to_sounds_device(EngineState *st, const struct call *call) {
    if (st->early_player || st->tones.is_connected() || !call_is_outgoing(call) ||
        sounds_device(st) == st->account.audio_player_dev)
        return;
    st->early_player = !audio_set_player(call_audio(call), "wasapi", sounds_device(st).c_str());
}

// The answer: from here on it is the other side's voice. When the early
// player is open, baresip waits here for it to close.
void voice_to_speaker(EngineState *st, const struct call *call) {
    if (!st->early_player)
        return;
    st->early_player = false;
    const std::string &speaker = st->account.audio_player_dev;
    if (const int err = audio_set_player(call_audio(call), "wasapi", speaker.empty() ? "default" : speaker.c_str())) {
        const MappedError mapped = map_errno(err);
        post_event(st, engine_error(mapped.code, "the voice could not be moved to the speaker: " + mapped.message));
    }
}

// A tone that cannot be played is only a line in the output: the call goes on.
void start_tone(EngineState *st, Tone tone) {
    stop_tone(st);
    if (!st->call_sounds)
        return;
    const bool repeat = tone == Tone::Ringback;
    if (const int err = st->player.start(tone, repeat, sounds_device(st)))
        std::fprintf(stderr, "engine: a call sound could not be played: %d\n", err);
    else if (!repeat)
        tmr_start(&st->tone_tmr, kToneEndCheckMs, on_tone_end_timer, st);
}

void stop_listening(EngineState *st) {
    tmr_cancel(&st->listen_tmr);
    st->listen_player.stop();
    if (!st->listening)
        return;
    st->listening = false;
    post_event(st, simple_event(EngineEventType::ListenChanged));
}

void on_listen_timer(void *arg) {
    auto *st = static_cast<EngineState *>(arg);
    if (st->listen_player.finished())
        stop_listening(st);
    else
        tmr_start(&st->listen_tmr, kToneEndCheckMs, on_listen_timer, st);
}

void listen(EngineState *st, const HoldMusic &music) {
    stop_listening(st);
    if (!music || st->current_call)
        return;
    EngineEvent e = simple_event(EngineEventType::ListenChanged);
    if (const int err = st->listen_player.start(*music, kHoldMusicRate, false, sounds_device(st))) {
        e.text = map_errno(err).message;
    } else {
        st->listening = e.listening = true;
        tmr_start(&st->listen_tmr, kToneEndCheckMs, on_listen_timer, st);
    }
    post_event(st, std::move(e));
}

void on_ringback_timer(void *arg) { start_tone(static_cast<EngineState *>(arg), Tone::Ringback); }

void play_action(EngineState *st, ToneAction action) {
    switch (action) {
    case ToneAction::None: break;
    case ToneAction::Stop: stop_tone(st); break;
    case ToneAction::Ringback: start_tone(st, Tone::Ringback); break;
    case ToneAction::RingbackSoon:
        tmr_start(&st->tone_tmr, kRingbackDelayMs, on_ringback_timer, st);
        break;
    case ToneAction::Connected: start_tone(st, Tone::Connected); break;
    case ToneAction::Failed: start_tone(st, Tone::Failed); break;
    case ToneAction::Ended: start_tone(st, Tone::Ended); break;
    }
}

// Call events are forwarded only for the call the UI shows: the one this
// engine started or accepted. baresip itself refuses a second incoming
// call (call_max_calls 1), so other calls are rare, but their events must
// never move the visible call.
bool is_current(const EngineState *st, const struct call *call) {
    return call && (!st->current_call || call == st->current_call);
}

// True when the request came from the address that answered our REGISTER.
// SIP is open on every interface, so anyone who can reach the port may
// send an INVITE. baresip makes this check itself with filter_registrar,
// but then refuses every other call and closes the TCP listener; here it
// is only asked, with the filter on for the length of the question.
bool from_registrar(const struct ua *ua, const struct sip_msg *msg) {
    struct config *cfg = conf_config();
    if (!cfg)
        return false;
    const uint32_t saved = cfg->sip.reg_filt;
    cfg->sip.reg_filt = ~uint32_t{0};
    const bool known = ua_req_check_origin(ua, msg);
    cfg->sip.reg_filt = saved;
    return known;
}

void on_bevent(enum bevent_ev ev, struct bevent *event, void *arg) {
    auto *st = static_cast<EngineState *>(arg);
    switch (ev) {
    case BEVENT_SIPSESS_CONN: {
        const struct sip_msg *msg = bevent_get_msg(event);
        if (msg && st->dnd) {
            // Do not disturb: refused before a call object exists, as
            // baresip's menu module does (modules/menu/menu.c).
            (void)sip_treply(NULL, uag_sip(), msg, 480, "Temporarily Unavailable");
            EngineEvent e = simple_event(EngineEventType::IncomingRefused);
            e.peer_uri = clean_line(pl_string(msg->from.auri), kMaxPeerText);
            e.peer_name = clean_line(pl_string(msg->from.dname), kMaxPeerText);
            e.text = "Do not disturb (480 Temporarily Unavailable)";
            post_event(st, std::move(e));
            break;
        }
        if (st->current_ua && msg) {
            st->incoming_from_server = from_registrar(st->current_ua, msg);
            (void)ua_accept(st->current_ua, msg);
        }
        break;
    }
    case BEVENT_CALL_INCOMING: {
        struct call *call = bevent_get_call(event);
        if (!call || st->current_call)
            break;
        st->current_call = call;
        st->early_player = false;
        begin_call_extras(st);
        stop_listening(st);
        play_action(st, st->tones.begin(false));
        EngineEvent e = peer_event(EngineEventType::IncomingCall, call);
        e.from_server = st->incoming_from_server;
        post_event(st, std::move(e));
        break;
    }
    case BEVENT_CALL_OUTGOING:
        if (struct call *call = bevent_get_call(event); is_current(st, call)) {
            st->current_call = call;
            st->early_player = false;
            begin_call_extras(st);
            stop_listening(st);
            play_action(st, st->tones.begin(true));
            post_event(st, peer_event(EngineEventType::OutgoingCall, call));
        }
        break;
    case BEVENT_CALL_RINGING:
    case BEVENT_CALL_PROGRESS: // the same, with sound from the server
        if (struct call *call = bevent_get_call(event); is_current(st, call)) {
            if (ev == BEVENT_CALL_PROGRESS)
                early_sound_to_sounds_device(st, call);
            play_action(st, ev == BEVENT_CALL_RINGING ? st->tones.ringing() : st->tones.progress());
            post_event(st, peer_event(EngineEventType::Ringing, call));
        }
        break;
    case BEVENT_CALL_RTPESTAB:
        if (is_current(st, bevent_get_call(event)))
            play_action(st, st->tones.media());
        break;
    case BEVENT_CALL_ANSWERED:
    case BEVENT_CALL_ESTABLISHED:
        if (struct call *call = bevent_get_call(event); is_current(st, call)) {
            voice_to_speaker(st, call);
            play_action(st, st->tones.connected());
            post_event(st, peer_event(EngineEventType::Connected, call));
            // Both events come for one answer.
            if (!st->auto_record_done && st->auto_record)
                start_recording(st);
            st->auto_record_done = true;
        }
        break;
    case BEVENT_CALL_CLOSED: {
        struct call *call = bevent_get_call(event);
        if (!is_current(st, call))
            break;
        st->current_call = nullptr;
        play_action(st, st->tones.closed(st->closing_local));
        end_call_extras(st);
        EngineEvent e = simple_event(EngineEventType::CallClosed);
        e.local = st->closing_local;
        if (const char *text = bevent_get_text(event); text && *text) {
            const MappedError mapped = map_bevent_text(text);
            e.code = mapped.code;
            e.text = mapped.message;
        }
        post_event(st, std::move(e));
        break;
    }
    case BEVENT_SIPSESS_FAILED: {
        // An incoming INVITE baresip refused before any call existed
        // (bad Via branch, unknown UA, max calls, ...): log only, it must
        // not touch the visible call.
        EngineEvent e = simple_event(EngineEventType::Notice);
        const char *text = bevent_get_text(event);
        e.text = std::string("incoming call refused: ") + (text && *text ? text : "unknown reason");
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
        EngineEvent e = error_event(EngineEventType::RegistrationChanged,
                                    bevent_get_text(event), "registration failed");
        e.registering = false;
        post_event(st, std::move(e));
        break;
    }
    case BEVENT_AUDIO_ERROR:
        post_event(st, error_event(EngineEventType::EngineError, bevent_get_text(event),
                                   "audio error"));
        break;
    default:
        break;
    }
}

void drop_direct_ua(EngineState *st) {
    if (st->direct_ua)
        ua_destroy(st->direct_ua);
    st->direct_ua = nullptr;
}

void drop_ua(EngineState *st) {
    drop_direct_ua(st);
    if (!st->current_ua)
        return;
    ua_stop_register(st->current_ua);
    ua_destroy(st->current_ua);
    st->current_ua = nullptr;
}

void post_unregistered(EngineState *st) {
    EngineEvent e = simple_event(EngineEventType::RegistrationChanged);
    e.registered = false;
    e.registering = false;
    post_event(st, std::move(e));
}

std::string account_aor(const Account &account, int regint) {
    std::string aor = "<sip:" + account.login + "@" + account.server + ":" +
                      std::to_string(account.port);
    if (account.transport == "tcp")
        aor += ";transport=tcp";
    return aor + ">;audio_source=wasapi,default;audio_player=wasapi,default;regint=" +
           std::to_string(regint) + ";audio_codecs=pcma,pcmu";
}

void set_devices(struct account *acc, const Account &account) {
    if (!account.audio_source_dev.empty())
        (void)account_set_ausrc_dev(acc, account.audio_source_dev.c_str());
    if (!account.audio_player_dev.empty())
        (void)account_set_auplay_dev(acc, account.audio_player_dev.c_str());
}

// The user agent to call uri with. baresip answers an authentication
// request from any host with the account's password (account_auth ignores
// the realm), so a call that does not go to the account's server is made
// by a twin of the account that has no password and never registers.
struct ua *call_ua(EngineState *st, const std::string &uri) {
    struct pl pl;
    pl_set_str(&pl, uri.c_str());
    struct sip_addr addr;
    if (!sip_addr_decode(&addr, &pl) &&
        may_use_credentials(pl_string(addr.uri.host), pl_string(addr.uri.params), st->account))
        return st->current_ua;
    drop_direct_ua(st); // made anew: the devices may have changed
    if (ua_alloc(&st->direct_ua, account_aor(st->account, 0).c_str()) || !st->direct_ua)
        return nullptr;
    if (struct account *acc = ua_account(st->direct_ua)) {
        set_devices(acc, st->account);
        (void)account_set_auth_pass(acc, "");
    }
    return st->direct_ua;
}

void select_account(EngineState *st, const std::string &account_id) {
    AccountStore store;
    std::string error;
    if (!store.load(error)) {
        post_event(st, engine_error(ErrorCode::InvalidAccount, "failed to load accounts: " + error));
        post_unregistered(st);
        return;
    }
    const Account *found = store.find_by_id(account_id);
    if (!found) {
        post_event(st, engine_error(ErrorCode::InvalidAccount, "no account with id " + account_id));
        post_unregistered(st);
        return;
    }
    Account account = *found;
    if (!validate_account(account, error)) {
        post_event(st, engine_error(ErrorCode::InvalidAccount, "invalid account: " + error));
        post_unregistered(st);
        return;
    }

    const std::string aor = account_aor(account, account.regint);

    struct ua *ua = nullptr;
    if (int err = ua_alloc(&ua, aor.c_str()); err || !ua) {
        post_event(st, engine_error(ErrorCode::InvalidAccount,
                                    "ua_alloc failed: " + std::to_string(err)));
        post_unregistered(st);
        return;
    }
    if (struct account *acc = ua_account(ua)) {
        set_devices(acc, account);
        (void)account_set_auth_user(acc, account.effective_auth_user().c_str());
        (void)account_set_auth_pass(acc, account.password.c_str());
    }
    if (st->current_ua != ua)
        drop_ua(st);
    st->current_ua = ua;
    st->account = account;
    st->account.password.clear(); // baresip has it; not needed here
    if (int err = ua_register(ua); err) {
        const MappedError mapped = map_errno(err);
        post_event(st, engine_error(mapped.code, "ua_register failed: " + mapped.message));
        post_unregistered(st);
    }
}

void hang_up(EngineState *st, bool reject) {
    if (st->current_ua && st->current_call) {
        // ua_hangup emits CALL_CLOSED synchronously (ua.c ua_hangupf);
        // closing_local marks that event as ours, so the UI does not
        // treat it as a failure.
        struct call *call = st->current_call;
        st->closing_local = true;
        ua_hangup(call_get_ua(call), call, reject ? 603 : 0, reject ? "Decline" : "Hung up");
        st->closing_local = false;
        if (st->current_call == call) {
            // CLOSED was not delivered; close the visible call anyway.
            st->current_call = nullptr;
            play_action(st, st->tones.closed(true));
            end_call_extras(st);
            EngineEvent e = simple_event(EngineEventType::CallClosed);
            e.local = true;
            post_event(st, std::move(e));
        }
    }
}

void run_command(EngineState *st, EngineCommand &cmd) {
    switch (cmd.type) {
    case EngineCommandType::Call: {
        if (st->current_call || !st->current_ua) {
            EngineEvent e = simple_event(EngineEventType::CallFailed);
            e.code = st->current_ua ? ErrorCode::Busy : ErrorCode::InvalidAccount;
            e.text = st->current_ua ? "a call is already active" : "no account selected";
            post_event(st, std::move(e));
            break;
        }
        struct call *call = nullptr;
        struct ua *ua = call_ua(st, cmd.text);
        if (int err = ua ? ua_connect(ua, &call, NULL, cmd.text.c_str(), VIDMODE_OFF)
                         : ENOMEM;
            err || !call) {
            const MappedError mapped = map_errno(err);
            EngineEvent e = simple_event(EngineEventType::CallFailed);
            e.code = mapped.code;
            e.text = "call could not start: " + mapped.message;
            play_action(st, ToneAction::Failed);
            post_event(st, std::move(e));
        } else {
            st->current_call = call;
        }
        break;
    }
    case EngineCommandType::Answer:
        if (st->current_ua && st->current_call)
            (void)ua_answer(call_get_ua(st->current_call), st->current_call, VIDMODE_OFF);
        break;
    case EngineCommandType::Hangup:
        hang_up(st, cmd.scode == 603);
        break;
    case EngineCommandType::Mute:
        if (st->current_call) {
            if (struct audio *audio = call_audio(st->current_call))
                audio_mute(audio, cmd.muted);
        }
        break;
    case EngineCommandType::Dtmf:
        if (st->current_call && cmd.digit)
            (void)call_send_digit(st->current_call, cmd.digit);
        break;
    case EngineCommandType::SetDevice:
        // Applies to the next call: the running call keeps its device.
        if (st->current_ua) {
            if (struct account *acc = ua_account(st->current_ua)) {
                const char *dev = cmd.device_id.empty() ? "default" : cmd.device_id.c_str();
                if (cmd.kind == DeviceKind::Source) {
                    (void)account_set_ausrc_dev(acc, dev);
                    st->account.audio_source_dev = cmd.device_id;
                } else {
                    (void)account_set_auplay_dev(acc, dev);
                    st->account.audio_player_dev = cmd.device_id;
                }
            }
        }
        break;
    case EngineCommandType::SelectAccount:
        // Never tear the UA down under an active call: both switching and
        // deselecting (an empty id, after the account was removed) wait.
        if (st->current_call) {
            post_event(st, engine_error(ErrorCode::Busy,
                                        cmd.text.empty() ? "cannot deselect the account during a call"
                                                         : "cannot switch accounts during a call"));
            break;
        }
        if (cmd.text.empty()) {
            drop_ua(st);
            post_unregistered(st);
            break;
        }
        select_account(st, cmd.text);
        break;
    case EngineCommandType::SetDnd:
        st->dnd = cmd.flag;
        break;
    case EngineCommandType::SetCallSounds:
        st->call_sounds = cmd.flag;
        st->sounds_device = cmd.device_id; // from the next sound on
        if (!cmd.flag)
            stop_tone(st);
        break;
    case EngineCommandType::SetRecording: // from the next recording on
        st->auto_record = cmd.flag;
        st->record_dir = cmd.text;
        st->record_fallback_dir = cmd.fallback_dir;
        break;
    case EngineCommandType::SetHoldMusic:
        st->hold_music = cmd.music;
        break;
    case EngineCommandType::Listen:
        listen(st, cmd.music);
        break;
    case EngineCommandType::Record:
    case EngineCommandType::Hold:
        // The call may have ended while the command was on its way.
        if (!st->current_call || call_state(st->current_call) != CALL_STATE_ESTABLISHED) {
            post_notice(st, cmd.type == EngineCommandType::Hold ? "Not held: the call is not connected"
                                                                : "Not recorded: the call is not connected");
        } else if (cmd.type == EngineCommandType::Hold) {
            set_hold(st, cmd.flag);
        } else if (cmd.flag) {
            start_recording(st);
        } else if (call_recorder_active()) {
            call_recorder_pause(true);
            post_recording(st, false, "Recording paused");
        }
        break;
    case EngineCommandType::Quit:
        break;
    }
}

void on_mqueue(int id, void *data, void *arg) {
    (void)data;
    auto *st = static_cast<EngineState *>(arg);
    if (id != kWake)
        return;
    std::vector<EngineCommand> commands;
    const bool quit = st->engine->take_commands(commands);
    for (EngineCommand &cmd : commands)
        run_command(st, cmd);
    if (quit) {
        hang_up(st, false); // ua_stop_all would drop the call without a word
        re_cancel();
    }
}

} // namespace

bool SipEngine::take_commands(std::vector<EngineCommand> &out) {
    std::lock_guard<std::mutex> lock(mutex_);
    out.assign(std::make_move_iterator(pending_.begin()), std::make_move_iterator(pending_.end()));
    pending_.clear();
    return quit_requested_;
}

void SipEngine::wake_locked() {
    if (mqueue_)
        (void)mqueue_push(static_cast<struct mqueue *>(mqueue_), kWake, nullptr);
}

bool SipEngine::publish_queue(void *mq) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (quit_requested_)
        return false;
    mqueue_ = mq;
    if (!pending_.empty())
        wake_locked(); // commands sent while the engine was starting
    return true;
}

void SipEngine::retire_queue() {
    std::lock_guard<std::mutex> lock(mutex_);
    mqueue_ = nullptr;
    running_ = false;
    pending_.clear();
}

void SipEngine::engine_thread(SipEngine *self) {
    EngineState st;
    st.engine = self;
    st.h_ui = self->h_ui_;
    std::string failure;
    BaresipRuntime runtime;

    // No sip_listen: baresip opens SIP on every local interface address
    // (net.c add_laddr_filter) with a port the system picks, so real
    // servers and peers are reachable and a second softphone on 5060 does
    // not collide. 127.0.0.1 is added below for loopback tests. Windows
    // Firewall asks once, on the first run, whether to allow this.
    // call_max_calls 1: baresip answers a second incoming INVITE with 486
    // itself while a call is up (uag.c sipsess_conn_handler).
    const std::string config_buf =
        "sip_transports udp,tcp\n"
        "call_max_calls 1\n"
        "audio_source wasapi,default\n"
        "audio_player wasapi,default\n"
        "module g711\n"
        "module wasapi\n"
        "module auconv\n"
        "module auresamp\n"
        "module uuid\n";

    dbg_init(DBG_INFO, DBG_NONE);

    // 127.0.0.1 is added on top of the interface addresses so calls to
    // loopback (tests, two copies on one machine) still work.
    if (!runtime.open({config_buf, true, true, true, true})) {
        failure = runtime.error();
        goto cleanup;
    }

    call_recorder_register();

    if (int err = bevent_register(on_bevent, &st); err) {
        failure = "bevent_register failed: " + std::to_string(err);
        goto cleanup;
    }
    st.bevent_registered = true;

    if (int err = mqueue_alloc(&st.mq, on_mqueue, &st); err) {
        failure = "mqueue_alloc failed: " + std::to_string(err);
        goto cleanup;
    }

    {
        EngineEvent e = simple_event(EngineEventType::DeviceList);
        e.devices = list_wasapi_devices();
        post_event(&st, std::move(e));
    }
    post_event(&st, simple_event(EngineEventType::EngineReady));

    // publish_queue and stop() share one lock: either stop() sees the
    // queue and wakes re_main, or this sees the quit and skips re_main.
    if (self->publish_queue(st.mq))
        (void)re_main(NULL);

cleanup:
    self->retire_queue();
    if (!failure.empty()) {
        std::fprintf(stderr, "engine: %s\n", failure.c_str());
        post_event(&st, engine_error(ErrorCode::Unknown, "engine stopped: " + failure, true));
    }
    st.mq = static_cast<struct mqueue *>(mem_deref(st.mq));
    stop_tone(&st);
    stop_listening(&st);
    tmr_cancel(&st.hold_tmr);
    st.call_sounds = false; // the calls closed below end in silence
    if (runtime.ua_ready())
        ua_stop_all(true);
    if (st.bevent_registered)
        bevent_unregister(on_bevent);
    st.player.close(); // needs baresip
    st.listen_player.close();
    call_recorder_unregister(); // a no-op when it was never registered
    runtime.close();
}

bool SipEngine::start(HWND h_ui) {
    if (thread_.joinable())
        return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        h_ui_ = h_ui;
        mqueue_ = nullptr;
        pending_.clear();
        quit_requested_ = false;
        running_ = true;
    }
    try {
        thread_ = std::thread(engine_thread, this);
    } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
        return false;
    }
    return true;
}

bool SipEngine::send(const EngineCommand &command) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ || quit_requested_)
        return false;
    pending_.push_back(command);
    wake_locked(); // no-op until the engine publishes its queue
    return true;
}

void SipEngine::stop() {
    if (!thread_.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_requested_ = true;
        wake_locked();
    }
    thread_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    mqueue_ = nullptr;
    running_ = false;
}

} // namespace sosip
