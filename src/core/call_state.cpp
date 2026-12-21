#include "core/call_state.h"

namespace sosip {

void CallStateMachine::reset() {
    state_ = CallState::Idle;
    peer_uri_.clear();
    peer_name_.clear();
    error_.clear();
    muted_ = false;
}

void CallStateMachine::on_outgoing(const std::string &peer_uri, const std::string &peer_name) {
    if (state_ != CallState::Idle)
        return;
    state_ = CallState::OutgoingRinging;
    peer_uri_ = peer_uri;
    peer_name_ = peer_name;
    error_.clear();
    muted_ = false;
}

void CallStateMachine::on_incoming(const std::string &peer_uri, const std::string &peer_name) {
    if (state_ != CallState::Idle)
        return;
    state_ = CallState::IncomingRinging;
    peer_uri_ = peer_uri;
    peer_name_ = peer_name;
    error_.clear();
    muted_ = false;
}

void CallStateMachine::on_ringing() {
    if (state_ == CallState::OutgoingRinging)
        state_ = CallState::OutgoingRinging; // ringing is the same visible state
}

void CallStateMachine::on_connected(const std::string &peer_uri, const std::string &peer_name) {
    if (state_ != CallState::OutgoingRinging && state_ != CallState::IncomingRinging)
        return;
    state_ = CallState::Connected;
    if (!peer_uri.empty())
        peer_uri_ = peer_uri;
    if (!peer_name.empty())
        peer_name_ = peer_name;
    error_.clear();
}

void CallStateMachine::on_ending() {
    if (state_ == CallState::OutgoingRinging || state_ == CallState::Connected ||
        state_ == CallState::IncomingRinging)
        state_ = CallState::Ending;
}

void CallStateMachine::on_closed(const std::string &text) {
    if (state_ == CallState::Idle)
        return;
    if ((state_ == CallState::OutgoingRinging || state_ == CallState::IncomingRinging) &&
        !text.empty()) {
        state_ = CallState::Failed;
        error_ = text;
        return;
    }
    reset();
}

void CallStateMachine::on_failed(const std::string &text) {
    if (state_ == CallState::Idle)
        return;
    state_ = CallState::Failed;
    error_ = text;
}

void CallStateMachine::set_muted(bool muted) {
    if (state_ == CallState::Connected)
        muted_ = muted;
}

} // namespace sosip
