#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "audio/devices.h"

#include <string>
#include <thread>
#include <vector>

// Baresip-free interface between the UI thread and the SIP engine.
// All baresip/re calls happen on the engine thread; commands travel
// via re mqueue, events via PostMessage(WM_APP_ENGINE_EVENT).
#define WM_APP_ENGINE_EVENT (WM_APP + 1)

namespace sosip {

enum class EngineEventType {
    EngineReady,        // engine thread initialised, device list follows
    EngineError,        // text: fatal init error
    RegistrationChanged, // registered/registering flags + text on failure
    IncomingCall,       // peer_uri / peer_name
    OutgoingCall,       // peer_uri / peer_name
    Ringing,            // peer_uri / peer_name
    Connected,          // peer_uri / peer_name
    CallClosed,         // text: reason, may be empty
    CallFailed,         // text: error
    DeviceList,         // devices
};

struct EngineEvent {
    EngineEventType type = EngineEventType::EngineReady;
    std::string peer_uri;
    std::string peer_name;
    std::string text;
    bool registered = false;
    bool registering = false;
    std::vector<WasapiDevice> devices;
};

// Heap-allocated payload posted with WM_APP_ENGINE_EVENT. The UI
// thread owns and deletes it after applying the event.
struct EngineEventMessage {
    EngineEvent event;
};

enum class EngineCommandType { Call, Answer, Hangup, Mute, Dtmf, SetDevice, SelectAccount, Quit };

struct EngineCommand {
    EngineCommandType type = EngineCommandType::Quit;
    std::string text;        // Call: URI. SelectAccount: account id.
    std::string device_id;   // SetDevice: empty = default
    DeviceKind kind = DeviceKind::Source;
    bool muted = false;      // Mute
    char digit = 0;          // Dtmf
    int scode = 0;           // Hangup: 0 = normal, 603 = reject
};

class ISipEngine {
public:
    virtual ~ISipEngine() = default;
    // Start the engine thread posting events to h_ui. Returns false if
    // the thread could not be started.
    virtual bool start(HWND h_ui) = 0;
    // Send a command (thread-safe). No-op when not started.
    virtual void send(const EngineCommand &command) = 0;
    // Send Quit and join the engine thread.
    virtual void stop() = 0;
};

class SipEngine : public ISipEngine {
public:
    SipEngine() = default;
    ~SipEngine() override { stop(); }
    SipEngine(const SipEngine &) = delete;
    SipEngine &operator=(const SipEngine &) = delete;

    bool start(HWND h_ui) override;
    void send(const EngineCommand &command) override;
    void stop() override;

private:
    static void engine_thread(SipEngine *self);
    HWND h_ui_ = nullptr;
    std::thread thread_;
    void *mqueue_ = nullptr; // struct mqueue*, engine-thread owned after start
    volatile bool running_ = false;
    volatile bool quit_requested_ = false;
};

} // namespace sosip
