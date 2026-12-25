#pragma once

#include <cstdint>
#include <vector>

namespace sosip {

// What the caller hears besides the call itself.
enum class Tone {
    Ringback,  // the other side rings: long beeps, repeated until stopped
    Connected, // answered: two short rising notes
    Failed,    // busy, no answer, error: four short beeps
    Ended,     // a connected call is over: two soft falling notes
};

constexpr std::uint32_t kToneRate = 16000;
// The device still holds this much sound when it has taken the end of a
// tone and is closed: every tone ends in as much silence.
constexpr std::uint32_t kToneTailSamples = kToneRate * 120 / 1000;

// Mono 16-bit samples at kToneRate.
std::vector<std::int16_t> make_tone(Tone tone);

enum class ToneAction {
    None,
    Stop,
    Ringback,
    RingbackSoon, // unless the server's own sound arrives first
    Connected,
    Failed,
    Ended,
};

// Decides what to play from the events of one call. No SIP, no sound.
class CallTones {
public:
    ToneAction begin(bool outgoing);
    // 180 without sound of its own.
    ToneAction ringing();
    // 180 or 183 that promises sound from the server (its own ringing, or a
    // voice). Some servers promise and send nothing.
    ToneAction progress();
    // The first sound of the call arrived.
    ToneAction media();
    // Reported twice for one call (answered, established).
    ToneAction connected();
    // local: hung up or rejected by this side.
    ToneAction closed(bool local);
    bool is_connected() const { return connected_; }

private:
    bool outgoing_ = false;
    bool ringback_ = false;
    bool media_ = false;
    bool connected_ = false;
};

} // namespace sosip
