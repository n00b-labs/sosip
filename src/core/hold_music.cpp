#include "core/hold_music.h"

#include <algorithm>
#include <cmath>

namespace sosip {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kLoudness = 0.09; // RMS, about -21 dB: like a voice
constexpr double kPeak = 0.7;
constexpr int kZeros = 12;         // zero crossings of the filter on each side
constexpr int kSteps = 256;        // table entries between two of them

// Half of a Hann-windowed sinc.
std::vector<double> filter_table() {
    std::vector<double> table(kZeros * kSteps + 2, 0.0);
    for (int i = 0; i <= kZeros * kSteps; ++i) {
        const double x = static_cast<double>(i) / kSteps;
        const double sinc = i == 0 ? 1.0 : std::sin(kPi * x) / (kPi * x);
        table[static_cast<std::size_t>(i)] = sinc * (0.5 + 0.5 * std::cos(kPi * x / kZeros));
    }
    return table;
}

std::vector<double> resample(const std::vector<float> &in, std::uint32_t rate) {
    const double ratio = static_cast<double>(rate) / kHoldMusicRate; // input samples per output one
    // Slightly below half the lower rate, so nothing folds back as a whistle.
    const double cutoff = (std::min)(1.0, 1.0 / ratio) * (rate == kHoldMusicRate ? 1.0 : 0.92);
    const std::vector<double> table = filter_table();
    const auto last = static_cast<long long>(in.size()) - 1;
    std::vector<double> out(static_cast<std::size_t>(in.size() / ratio));
    for (std::size_t n = 0; n < out.size(); ++n) {
        const double at = n * ratio;
        const double reach = kZeros / cutoff;
        const long long from = (std::max)(0LL, static_cast<long long>(std::ceil(at - reach)));
        const long long to = (std::min)(last, static_cast<long long>(std::floor(at + reach)));
        double sum = 0;
        for (long long i = from; i <= to; ++i) {
            const double place = std::abs(i - at) * cutoff * kSteps;
            const auto k = static_cast<std::size_t>(place);
            sum += in[static_cast<std::size_t>(i)] * (table[k] + (table[k + 1] - table[k]) * (place - k));
        }
        out[n] = sum * cutoff;
    }
    return out;
}

} // namespace

std::vector<std::int16_t> make_hold_music(const std::vector<float> &mono, std::uint32_t rate) {
    if (mono.empty() || rate == 0)
        return {};
    std::vector<double> sound = resample(mono, rate);
    double peak = 0, power = 0;
    for (const double v : sound) {
        peak = (std::max)(peak, std::abs(v));
        power += v * v;
    }
    if (peak < 1e-4)
        return {};
    const double gain = (std::min)(kLoudness / std::sqrt(power / sound.size()), kPeak / peak);
    const double fade = kHoldMusicRate * 0.005;
    std::vector<std::int16_t> out(sound.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double edge = (std::min)({1.0, i / fade, (out.size() - 1 - i) / fade});
        out[i] = static_cast<std::int16_t>(std::lround(32767.0 * gain * edge * sound[i]));
    }
    return out;
}

} // namespace sosip
