#include "sip/tone_player.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <system_error>
#include <utility>

#include <re.h>
#include <rem.h>
#include "baresip.h"

namespace sosip {

struct TonePlayer::Stream {
    std::vector<std::int16_t> samples;
    std::size_t pos = 0; // the device's thread only
    bool repeat = false;
    std::atomic<bool> silent{false};
    std::atomic<bool> finished{false};
    struct auplay_st *device = nullptr;

    ~Stream() { mem_deref(device); } // waits for the device's thread

    // The device's thread: fill the next piece.
    static void write(struct auframe *af, void *arg) {
        auto *s = static_cast<Stream *>(arg);
        auto *out = static_cast<std::int16_t *>(af->sampv);
        std::size_t left = af->sampc;
        while (left && !s->silent) {
            if (s->pos == s->samples.size()) {
                if (!s->repeat) {
                    s->finished = true;
                    break;
                }
                s->pos = 0;
            }
            const std::size_t n = (std::min)(left, s->samples.size() - s->pos);
            std::memcpy(out, s->samples.data() + s->pos, n * sizeof(*out));
            s->pos += n;
            out += n;
            left -= n;
        }
        std::memset(out, 0, left * sizeof(*out));
    }
};

TonePlayer::TonePlayer() = default;
TonePlayer::~TonePlayer() { close(); }

int TonePlayer::start(Tone tone, bool repeat, const std::string &device) {
    return start(make_tone(tone), kToneRate, repeat, device);
}

int TonePlayer::start(std::vector<std::int16_t> samples, std::uint32_t rate, bool repeat, const std::string &device) {
    stop();
    auto stream = std::make_unique<Stream>();
    stream->samples = std::move(samples);
    stream->repeat = repeat;
    struct auplay_prm prm = {};
    prm.srate = rate;
    prm.ch = 1;
    prm.ptime = 40;
    prm.fmt = AUFMT_S16LE;
    if (const int err = auplay_alloc(&stream->device, baresip_auplayl(), "wasapi", &prm,
                                     device.empty() ? "default" : device.c_str(), Stream::write, stream.get()))
        return err;
    stream_ = std::move(stream);
    return 0;
}

void TonePlayer::stop() {
    std::erase_if(closing_, [](const std::future<void> &f) {
        return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
    if (!stream_)
        return;
    stream_->silent = true;
    try {
        closing_.push_back(std::async(std::launch::async, [s = std::move(stream_)]() mutable { s.reset(); }));
    } catch (const std::system_error &) {
        // No thread to be had: the stream was closed here instead.
    }
    stream_.reset();
}

bool TonePlayer::finished() const { return stream_ && stream_->finished; }

void TonePlayer::close() {
    stop();
    for (const std::future<void> &f : closing_)
        f.wait();
    closing_.clear();
}

} // namespace sosip
