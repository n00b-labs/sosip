#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "audio/devices.h"
#include "core/hold_music.h"
#include "support/errors.h"

#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Baresip-free interface between the UI thread and the SIP engine.
// All baresip/re calls happen on the engine thread; commands wait in a
// mutex-guarded queue and an re mqueue message wakes the engine thread;
// events travel via PostMessage(WM_APP_ENGINE_EVENT).
#define WM_APP_ENGINE_EVENT (WM_APP + 1)

namespace sosip {

enum class EngineEventType {
    EngineReady,        // engine thread initialised, device list follows
    EngineError,        // text + code: init error or a refused command
    RegistrationChanged, // registered/registering flags + text/code on failure
    IncomingCall,       // peer_uri / peer_name
    OutgoingCall,       // peer_uri / peer_name
    Ringing,            // peer_uri / peer_name
    Connected,          // peer_uri / peer_name
    CallClosed,         // text: reason, may be empty; local: closed by us
    CallFailed,         // text + code
    DeviceList,         // devices
    Notice,             // text: log only, changes no state
    IncomingRefused,    // peer_uri / peer_name / text: refused before a call existed (DND)
    // recording: sound is being written now. text: why it changed, for the log.
    RecordingChanged,
    // The call's file is finished. text: the file, empty when no sound came;
    // seconds: its length. Sent before CallClosed.
    RecordingSaved,
    HoldChanged,        // on_hold
    ListenChanged,      // listening; text: why it could not start
};

struct EngineEvent {
    EngineEventType type = EngineEventType::EngineReady;
    std::string peer_uri;
    std::string peer_name;
    // Human-readable detail (raw baresip text stays in the log only via
    // this field; the UI shows code + message, see support/errors.h).
    std::string text;
    ErrorCode code = ErrorCode::Ok;
    bool registered = false;
    bool registering = false;
    bool fatal = false; // EngineError: the engine thread has stopped
    bool local = false; // CallClosed: hung up or rejected by this side
    bool from_server = false; // IncomingCall: sent by the server the account is registered with
    bool recording = false; // RecordingChanged: a recording is running now
    double seconds = 0;     // RecordingSaved
    bool on_hold = false;   // HoldChanged: this side holds the call
    bool listening = false; // ListenChanged: the hold music plays in the speaker
    std::vector<WasapiDevice> devices;
};

// Heap-allocated payload posted with WM_APP_ENGINE_EVENT. The UI
// thread owns and deletes it after applying the event.
struct EngineEventMessage {
    EngineEvent event;
};

enum class EngineCommandType {
    Call, Answer, Hangup, Mute, Dtmf, SetDevice, SelectAccount,
    SetDnd, // flag: refuse incoming calls with 480
    // flag: play ringing, connect and end signals. device_id: where, and also
    // where the server's own ringing goes; empty = the account's speaker.
    SetCallSounds,
    // flag: record every call from its answer. text: the folder, for every
    // recording; fallback_dir: used when that one takes no file.
    SetRecording,
    Record, // the connected call. flag on: start or go on; off: pause
    Hold,   // the connected call. flag on: hold; off: resume
    // music: what a held call hears, from the next hold on. Null: SIP hold,
    // where the server decides what the other side hears.
    SetHoldMusic,
    // music: played once where the call sounds go, as the other side would
    // hear it. Null: stop. A call stops it too.
    Listen,
    Quit
};

struct EngineCommand {
    EngineCommandType type = EngineCommandType::Quit;
    std::string text;        // Call: URI. SelectAccount: account id.
    std::string device_id;   // SetDevice: empty = default. SetCallSounds
    std::string fallback_dir; // SetRecording
    HoldMusic music;          // SetHoldMusic, Listen
    DeviceKind kind = DeviceKind::Source;
    bool muted = false;      // Mute
    char digit = 0;          // Dtmf
    int scode = 0;           // Hangup: 0 = normal, 603 = reject
    bool flag = false;       // SetDnd, SetCallSounds, SetRecording, Record, Hold
};

class ISipEngine {
public:
    virtual ~ISipEngine() = default;
    // Start the engine thread posting events to h_ui. Returns false if
    // the thread could not be started.
    virtual bool start(HWND h_ui) = 0;
    // Queue a command (thread-safe). Commands sent before the engine is
    // ready wait and run once it is. Returns false when the command was
    // dropped: the engine is not running (never started, failed, stopped).
    virtual bool send(const EngineCommand &command) = 0;
    // Ask the engine to quit and join its thread.
    virtual void stop() = 0;
};

class SipEngine : public ISipEngine {
public:
    SipEngine() = default;
    ~SipEngine() override { stop(); }
    SipEngine(const SipEngine &) = delete;
    SipEngine &operator=(const SipEngine &) = delete;

    bool start(HWND h_ui) override;
    bool send(const EngineCommand &command) override;
    void stop() override;

    // Engine thread only: take every queued command. Returns true when a
    // quit was requested.
    bool take_commands(std::vector<EngineCommand> &out);

private:
    static void engine_thread(SipEngine *self);
    // Engine thread: publish the re mqueue so send() can wake it.
    // Returns false when a quit was requested before the engine was ready.
    bool publish_queue(void *mq);
    // Engine thread: stop accepting commands and forget the mqueue.
    void retire_queue();
    void wake_locked();

    HWND h_ui_ = nullptr;
    std::thread thread_;
    std::mutex mutex_;                  // guards everything below
    void *mqueue_ = nullptr;            // struct mqueue*, set while the engine runs
    std::deque<EngineCommand> pending_; // commands not yet taken by the engine
    bool running_ = false;              // accepting commands
    bool quit_requested_ = false;
};

} // namespace sosip
