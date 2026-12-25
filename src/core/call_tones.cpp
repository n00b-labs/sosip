#include "core/call_tones.h"

#include <algorithm>
#include <cmath>

namespace sosip {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kLineHz = 425.0; // the usual tone of European telephone networks

using Samples = std::vector<std::int16_t>;

std::size_t samples_of(int ms) { return static_cast<std::size_t>(kToneRate) * ms / 1000; }

void silence(Samples &out, int ms) { out.resize(out.size() + samples_of(ms), 0); }

// An even beep; its edges are faded so that they do not click.
void beep(Samples &out, double hz, int ms, double level) {
    const std::size_t n = samples_of(ms);
    const double fade = static_cast<double>(samples_of(10));
    for (std::size_t i = 0; i < n; ++i) {
        const double edge = std::min({1.0, i / fade, (n - 1 - i) / fade});
        out.push_back(static_cast<std::int16_t>(
            32767.0 * level * edge * std::sin(2.0 * kPi * hz * i / kToneRate)));
    }
}

// A struck note that dies away, mixed in from `at_ms` on.
void note(Samples &out, double hz, int at_ms, int ms, double level) {
    const std::size_t from = samples_of(at_ms), n = samples_of(ms);
    const double attack = static_cast<double>(samples_of(4)), release = static_cast<double>(samples_of(20));
    if (out.size() < from + n)
        out.resize(from + n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const double edge = std::min({1.0, i / attack, (n - 1 - i) / release});
        const double t = static_cast<double>(i) / kToneRate;
        const double wave = std::sin(2.0 * kPi * hz * t) + 0.25 * std::sin(4.0 * kPi * hz * t);
        const double value = out[from + i] + 32767.0 * level * edge * std::exp(-9.0 * t) * wave;
        out[from + i] = static_cast<std::int16_t>(std::clamp(value, -32767.0, 32767.0));
    }
}

} // namespace

std::vector<std::int16_t> make_tone(Tone tone) {
    Samples out;
    switch (tone) {
    case Tone::Ringback:
        beep(out, kLineHz, 1000, 0.18);
        silence(out, 4000);
        break;
    case Tone::Connected:
        note(out, 880.0, 0, 280, 0.25);
        note(out, 1318.5, 110, 330, 0.25);
        silence(out, 160);
        break;
    case Tone::Failed:
        for (int i = 0; i < 4; ++i) {
            beep(out, kLineHz, 320, 0.18);
            silence(out, 320);
        }
        break;
    case Tone::Ended:
        note(out, 659.3, 0, 240, 0.15);
        note(out, 440.0, 130, 310, 0.15);
        silence(out, 160);
        break;
    }
    return out;
}

ToneAction CallTones::begin(bool outgoing) {
    *this = CallTones{};
    outgoing_ = outgoing;
    return ToneAction::Stop; // what is left of the previous call
}

ToneAction CallTones::ringing() {
    if (!outgoing_ || connected_ || ringback_)
        return ToneAction::None;
    ringback_ = true;
    return ToneAction::Ringback;
}

ToneAction CallTones::progress() {
    if (!outgoing_ || connected_)
        return ToneAction::None;
    if (media_) {
        ringback_ = false;
        return ToneAction::Stop;
    }
    if (ringback_)
        return ToneAction::None; // goes on until the sound arrives
    ringback_ = true;
    return ToneAction::RingbackSoon;
}

ToneAction CallTones::media() {
    media_ = true;
    if (!ringback_ || connected_)
        return ToneAction::None;
    ringback_ = false;
    return ToneAction::Stop;
}

ToneAction CallTones::connected() {
    if (connected_)
        return ToneAction::None;
    connected_ = true;
    ringback_ = false;
    return ToneAction::Connected;
}

ToneAction CallTones::closed(bool local) {
    const bool was_connected = connected_, failed = outgoing_ && !connected_ && !local;
    *this = CallTones{};
    return was_connected ? ToneAction::Ended : failed ? ToneAction::Failed : ToneAction::Stop;
}

} // namespace sosip
