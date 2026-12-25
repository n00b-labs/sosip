#include "sip/call_recorder.h"

#include "core/recording.h"
#include "support/text.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <mutex>

#include <re.h>
#include <rem.h>
#include "baresip.h"

namespace sosip {
namespace {

constexpr std::uint64_t kFrameBytes = 4;               // 16-bit stereo
constexpr std::uint64_t kHeaderEvery = 2 * 8000 * kFrameBytes; // two seconds at 8 kHz

using Clock = std::chrono::steady_clock;

struct Recording {
    std::mutex mutex;
    std::FILE *file = nullptr;
    std::filesystem::path path;
    StereoMixer mixer{4000}; // half a second at 8 kHz
    std::uint32_t srate = 0;  // from the first frame
    std::uint64_t data_bytes = 0;
    std::uint64_t header_bytes = 0; // data_bytes when the header was written last
    bool write_failed = false;
    bool paused = false;
    bool held = false;
    // The held time being measured: since when, and the length of the file then.
    bool measuring = false;
    Clock::time_point held_since{};
    std::uint64_t held_from_bytes = 0;
    HoldMusic music; // playing now
    std::size_t music_at = 0;
};

Recording g_rec;

// Everything below down to usable() runs under g_rec.mutex.

std::uint32_t sample_rate() { return g_rec.srate ? g_rec.srate : 8000; }

// The sizes in the header follow the file, so it can be played even when the
// program does not get to finish it.
void write_header() {
    const std::uint32_t bytes = static_cast<std::uint32_t>((std::min<std::uint64_t>)(g_rec.data_bytes, 0xffffffd0u));
    const std::string header = wav_header(sample_rate(), 2, bytes);
    if (std::fseek(g_rec.file, 0, SEEK_SET) != 0 ||
        std::fwrite(header.data(), 1, header.size(), g_rec.file) != header.size() ||
        std::fflush(g_rec.file) != 0 || std::fseek(g_rec.file, 0, SEEK_END) != 0)
        g_rec.write_failed = true;
    g_rec.header_bytes = g_rec.data_bytes;
}

void write_samples(const std::vector<std::int16_t> &samples) {
    if (!g_rec.file || samples.empty())
        return;
    const std::size_t n = std::fwrite(samples.data(), sizeof(std::int16_t), samples.size(), g_rec.file);
    if (n != samples.size())
        g_rec.write_failed = true;
    g_rec.data_bytes += n * sizeof(std::int16_t);
    if (g_rec.data_bytes - g_rec.header_bytes >= kHeaderEvery)
        write_header();
}

void measure_hold() {
    if (!g_rec.file || !g_rec.held || g_rec.paused || g_rec.measuring)
        return;
    write_samples(g_rec.mixer.flush());
    g_rec.measuring = true;
    g_rec.held_since = Clock::now();
    g_rec.held_from_bytes = g_rec.data_bytes;
}

// The held time that brought no frames at all (the other side may switch the
// sound off both ways) becomes silence here.
void fill_hold() {
    if (!g_rec.measuring)
        return;
    g_rec.measuring = false;
    write_samples(g_rec.mixer.flush());
    const double held = std::chrono::duration<double>(Clock::now() - g_rec.held_since).count();
    const auto expected = static_cast<std::uint64_t>(held * sample_rate());
    const std::uint64_t have = (g_rec.data_bytes - g_rec.held_from_bytes) / kFrameBytes;
    if (expected <= have + sample_rate() / 2)
        return;
    const std::vector<std::int16_t> second(sample_rate() * 2);
    for (std::uint64_t left = expected - have; left > 0 && !g_rec.write_failed;) {
        const std::uint64_t n = (std::min<std::uint64_t>)(left, sample_rate());
        write_samples(n == sample_rate() ? second : std::vector<std::int16_t>(static_cast<std::size_t>(n) * 2));
        left -= n;
    }
}

// Whether frames are taken now; the first one gives the sample rate.
bool taking(const struct auframe *af) {
    if (!g_rec.file || g_rec.paused)
        return false;
    if (!g_rec.srate)
        g_rec.srate = af->srate;
    return true;
}

// Only mono 16-bit frames are taken: G.711 calls are 8 kHz mono, and
// baresip's default sample format for the filter chain is S16LE.
bool usable(const struct auframe *af) {
    return af && af->sampv && af->fmt == AUFMT_S16LE && af->ch == 1;
}

struct EncState {
    struct aufilt_enc_st af; // base class: must stay first
};

struct DecState {
    struct aufilt_dec_st af; // base class: must stay first
};

void enc_destructor(void *arg) { list_unlink(&static_cast<EncState *>(arg)->af.le); }
void dec_destructor(void *arg) { list_unlink(&static_cast<DecState *>(arg)->af.le); }

int encode_update(struct aufilt_enc_st **stp, void **ctx, const struct aufilt *af,
                  struct aufilt_prm *prm, const struct audio *au) {
    (void)ctx;
    (void)af;
    (void)prm;
    (void)au;
    if (!stp)
        return EINVAL;
    auto *st = static_cast<EncState *>(mem_zalloc(sizeof(EncState), enc_destructor));
    if (!st)
        return ENOMEM;
    *stp = &st->af;
    return 0;
}

int decode_update(struct aufilt_dec_st **stp, void **ctx, const struct aufilt *af,
                  struct aufilt_prm *prm, const struct audio *au) {
    (void)ctx;
    (void)af;
    (void)prm;
    (void)au;
    if (!stp)
        return EINVAL;
    auto *st = static_cast<DecState *>(mem_zalloc(sizeof(DecState), dec_destructor));
    if (!st)
        return ENOMEM;
    *stp = &st->af;
    return 0;
}

// The next piece of the music takes the frame's place.
void play_music(struct auframe *af) {
    const std::vector<std::int16_t> &music = *g_rec.music;
    auto *out = static_cast<std::int16_t *>(af->sampv);
    for (std::size_t i = 0; i < af->sampc; ++i) {
        out[i] = music[g_rec.music_at];
        g_rec.music_at = (g_rec.music_at + 1) % music.size();
    }
}

// Audio threads: the filter only copies the audio, except while music plays.
// The frame is silenced first: whatever its format, no microphone gets out.
int encode(struct aufilt_enc_st *st, struct auframe *af) {
    (void)st;
    if (!af || !af->sampv)
        return 0;
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (g_rec.held || g_rec.music)
        auframe_mute(af);
    if (!usable(af))
        return 0;
    if (taking(af)) {
        g_rec.mixer.push_left(static_cast<const std::int16_t *>(af->sampv), af->sampc);
        write_samples(g_rec.mixer.take());
    }
    if (g_rec.music && af->srate == kHoldMusicRate)
        play_music(af);
    return 0;
}

int decode(struct aufilt_dec_st *st, struct auframe *af) {
    (void)st;
    if (!af || !af->sampv)
        return 0;
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (g_rec.music)
        auframe_mute(af);
    if (!usable(af) || !taking(af))
        return 0;
    g_rec.mixer.push_right(static_cast<const std::int16_t *>(af->sampv), af->sampc);
    write_samples(g_rec.mixer.take());
    return 0;
}

struct aufilt g_filter = {LE_INIT, "sosip_rec", false, encode_update, encode, decode_update, decode};

} // namespace

void call_recorder_register() { aufilt_register(baresip_aufiltl(), &g_filter); }

void call_recorder_unregister() {
    FinishedRecording finished;
    (void)call_recorder_stop(finished);
    aufilt_unregister(&g_filter);
}

bool call_recorder_start(std::filesystem::path &path, std::string &error) {
    if (call_recorder_active()) {
        error = "a recording is already running";
        return false;
    }
    // Not under the mutex: a slow disk would hold up the sound of the call.
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::FILE *file = create_new_file(path);
    if (!file) {
        error = "cannot create " + path_to_utf8(path);
        return false;
    }
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    g_rec.file = file;
    g_rec.path = path;
    g_rec.mixer = StereoMixer(4000);
    g_rec.srate = 0;
    g_rec.data_bytes = 0;
    g_rec.write_failed = false;
    g_rec.paused = false;
    g_rec.measuring = false;
    write_header();
    if (g_rec.write_failed) {
        std::fclose(file);
        g_rec.file = nullptr;
        std::filesystem::remove(path, ec);
        error = "cannot write to " + path_to_utf8(path);
        return false;
    }
    measure_hold(); // started while the call is on hold
    return true;
}

void call_recorder_pause(bool paused) {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (!g_rec.file || g_rec.paused == paused)
        return;
    if (paused) {
        fill_hold();
        write_samples(g_rec.mixer.flush());
        write_header();
    }
    g_rec.paused = paused;
    measure_hold();
}

void call_recorder_hold(bool held) {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (g_rec.held == held)
        return;
    g_rec.held = held;
    if (held)
        measure_hold();
    else
        fill_hold();
}

void call_filter_music(HoldMusic music) {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    g_rec.music = music && !music->empty() ? std::move(music) : nullptr;
    g_rec.music_at = 0;
}

bool call_recorder_stop(FinishedRecording &finished) {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (!g_rec.file)
        return false;
    fill_hold();
    if (!g_rec.paused)
        write_samples(g_rec.mixer.flush());
    write_header();
    if (std::fclose(g_rec.file) != 0)
        g_rec.write_failed = true;
    g_rec.file = nullptr;
    finished = FinishedRecording{};
    finished.complete = !g_rec.write_failed;
    if (g_rec.data_bytes == 0) {
        std::error_code ec;
        std::filesystem::remove(g_rec.path, ec);
        return true;
    }
    finished.path = g_rec.path;
    finished.seconds = static_cast<double>(g_rec.data_bytes) / (static_cast<double>(kFrameBytes) * sample_rate());
    return true;
}

bool call_recorder_active() {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    return g_rec.file != nullptr;
}

} // namespace sosip
