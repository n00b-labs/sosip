#pragma once

#include <string>

namespace sosip {

// Connecting: our call is sent, the other side does not ring yet.
enum class CallState { Idle, IncomingRinging, Connecting, OutgoingRinging, Connected, Ending, Failed };

// Pure call state machine for the UI. No SIP, no threads: the engine
// reports events and the UI applies them here, then gates buttons on
// the can_* predicates.
class CallStateMachine {
public:
    CallState state() const { return state_; }
    const std::string &peer_uri() const { return peer_uri_; }
    const std::string &peer_name() const { return peer_name_; }
    const std::string &error() const { return error_; }
    bool muted() const { return muted_; }
    bool held() const { return held_; } // this side holds the call

    // Failed is a resting state like Idle: it only keeps the error text
    // on screen until clear_error() or the next call.
    bool idle() const { return state_ == CallState::Idle || state_ == CallState::Failed; }
    bool can_call(bool has_number) const { return idle() && has_number; }
    bool can_hangup() const {
        return state_ == CallState::IncomingRinging || outgoing() || state_ == CallState::Connected;
    }
    // Our call, not answered yet.
    bool outgoing() const {
        return state_ == CallState::Connecting || state_ == CallState::OutgoingRinging;
    }
    bool can_mute() const { return state_ == CallState::Connected; }
    bool can_accept() const { return state_ == CallState::IncomingRinging; }
    bool can_dtmf() const { return state_ == CallState::Connected; }
    bool can_hold() const { return state_ == CallState::Connected; }

    void reset();
    void on_outgoing(const std::string &peer_uri, const std::string &peer_name);
    void on_incoming(const std::string &peer_uri, const std::string &peer_name);
    void on_ringing();
    void on_connected(const std::string &peer_uri, const std::string &peer_name);
    void on_ending();
    void on_closed(const std::string &text);
    void on_failed(const std::string &text);
    // Failed -> Idle; does nothing in any other state.
    void clear_error();
    void set_muted(bool muted);
    void set_held(bool held);

private:
    CallState state_ = CallState::Idle;
    std::string peer_uri_;
    std::string peer_name_;
    std::string error_;
    bool muted_ = false;
    bool held_ = false;
};

} // namespace sosip
