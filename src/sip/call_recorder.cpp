#include "sip/call_recorder.h"

#include "core/recording.h"
#include "support/text.h"

#include <cstdio>
#include <mutex>

#include <re.h>
#include <rem.h>
#include "baresip.h"

namespace sosip {
namespace {

struct Recording {
    std::mutex mutex;
    std::FILE *file = nullptr;
    std::filesystem::path path;
    StereoMixer mixer{4000}; // half a second at 8 kHz
    std::uint32_t srate = 0;  // from the first microphone frame
    std::uint64_t data_bytes = 0;
};

Recording g_rec;

// Under g_rec.mutex.
void write_samples(const std::vector<std::int16_t> &samples) {
    if (!g_rec.file || samples.empty())
        return;
    const std::size_t n = std::fwrite(samples.data(), sizeof(std::int16_t), samples.size(), g_rec.file);
    g_rec.data_bytes += n * sizeof(std::int16_t);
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

// Audio threads: a filter never changes the audio, it only copies it.
int encode(struct aufilt_enc_st *st, struct auframe *af) {
    (void)st;
    if (!usable(af))
        return 0;
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (!g_rec.file)
        return 0;
    if (!g_rec.srate)
        g_rec.srate = af->srate;
    g_rec.mixer.push_left(static_cast<const std::int16_t *>(af->sampv), af->sampc);
    write_samples(g_rec.mixer.take());
    return 0;
}

int decode(struct aufilt_dec_st *st, struct auframe *af) {
    (void)st;
    if (!usable(af))
        return 0;
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (!g_rec.file)
        return 0;
    g_rec.mixer.push_right(static_cast<const std::int16_t *>(af->sampv), af->sampc);
    write_samples(g_rec.mixer.take());
    return 0;
}

struct aufilt g_filter = {LE_INIT, "sosip_rec", false, encode_update, encode, decode_update, decode};

} // namespace

void call_recorder_register() { aufilt_register(baresip_aufiltl(), &g_filter); }

void call_recorder_unregister() {
    std::filesystem::path saved;
    double seconds = 0;
    (void)call_recorder_stop(saved, seconds);
    aufilt_unregister(&g_filter);
}

bool call_recorder_start(std::filesystem::path &path, std::string &error) {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (g_rec.file) {
        error = "a recording is already running";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::FILE *file = create_new_file(path);
    if (!file) {
        error = "cannot create " + path_to_utf8(path);
        return false;
    }
    const std::string placeholder(44, '\0'); // the header is written at the end
    std::fwrite(placeholder.data(), 1, placeholder.size(), file);
    g_rec.file = file;
    g_rec.path = path;
    g_rec.mixer = StereoMixer(4000);
    g_rec.srate = 0;
    g_rec.data_bytes = 0;
    return true;
}

bool call_recorder_stop(std::filesystem::path &saved, double &seconds) {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    if (!g_rec.file)
        return false;
    write_samples(g_rec.mixer.flush());
    const std::uint32_t srate = g_rec.srate ? g_rec.srate : 8000;
    const std::uint32_t bytes = g_rec.data_bytes > 0xffffffd0ull
                                    ? 0xffffffd0u
                                    : static_cast<std::uint32_t>(g_rec.data_bytes);
    const std::string header = wav_header(srate, 2, bytes);
    std::fseek(g_rec.file, 0, SEEK_SET);
    std::fwrite(header.data(), 1, header.size(), g_rec.file);
    std::fclose(g_rec.file);
    g_rec.file = nullptr;
    saved = g_rec.path;
    seconds = static_cast<double>(bytes) / (4.0 * srate);
    return true;
}

bool call_recorder_active() {
    std::lock_guard<std::mutex> lock(g_rec.mutex);
    return g_rec.file != nullptr;
}

} // namespace sosip
