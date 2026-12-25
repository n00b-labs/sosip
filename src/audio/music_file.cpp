#include "audio/music_file.h"

#include <windows.h>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>
#include <vector>

namespace sosip {
namespace {

using Microsoft::WRL::ComPtr;

constexpr DWORD kAudio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);

std::string failed(const char *what, HRESULT hr) {
    char text[96];
    std::snprintf(text, sizeof(text), "%s (0x%08lx)", what, static_cast<unsigned long>(hr));
    return text;
}

struct Format {
    UINT32 rate = 0, channels = 0, bits = 0;
    bool is_float = false;
};

HRESULT ask_for(IMFSourceReader *reader, const GUID &subtype) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_SUBTYPE, subtype);
    return SUCCEEDED(hr) ? reader->SetCurrentMediaType(kAudio, nullptr, type.Get()) : hr;
}

HRESULT current_format(IMFSourceReader *reader, Format &format) {
    ComPtr<IMFMediaType> type;
    GUID subtype{};
    HRESULT hr = reader->GetCurrentMediaType(kAudio, &type);
    if (SUCCEEDED(hr))
        hr = type->GetGUID(MF_MT_SUBTYPE, &subtype);
    if (SUCCEEDED(hr))
        hr = type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &format.rate);
    if (SUCCEEDED(hr))
        hr = type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &format.channels);
    if (SUCCEEDED(hr))
        hr = type->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &format.bits);
    format.is_float = subtype == MFAudioFormat_Float;
    const bool known = format.is_float ? format.bits == 32
                                       : subtype == MFAudioFormat_PCM &&
                                             (format.bits == 8 || format.bits == 16 || format.bits == 24);
    return SUCCEEDED(hr) && (!known || !format.rate || !format.channels) ? MF_E_INVALIDMEDIATYPE : hr;
}

float sample_at(const BYTE *p, const Format &format) {
    if (format.is_float) {
        float v = 0;
        std::memcpy(&v, p, sizeof(v));
        return v > -8.f && v < 8.f ? v : 0.f; // also drops NaN
    }
    if (format.bits == 8)
        return (p[0] - 128) / 128.f;
    if (format.bits == 16) {
        std::int16_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        return v / 32768.f;
    }
    const std::int32_t v = static_cast<std::int32_t>(static_cast<std::uint32_t>(p[0]) << 8 |
                                                     static_cast<std::uint32_t>(p[1]) << 16 |
                                                     static_cast<std::uint32_t>(p[2]) << 24);
    return static_cast<float>(v / 2147483648.0);
}

// Media Foundation is started.
std::string decode(const std::filesystem::path &path, std::vector<float> &mono, std::uint32_t &rate) {
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader);
    if (FAILED(hr))
        return failed("Windows cannot open it as music", hr);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    hr = reader->SetStreamSelection(kAudio, TRUE);
    if (FAILED(hr))
        return failed("there is no sound in it", hr);
    Format format;
    hr = ask_for(reader.Get(), MFAudioFormat_PCM);
    if (FAILED(hr))
        hr = ask_for(reader.Get(), MFAudioFormat_Float);
    if (SUCCEEDED(hr))
        hr = current_format(reader.Get(), format);
    if (FAILED(hr))
        return failed("Windows cannot decode it", hr);
    rate = format.rate;
    const std::size_t most = static_cast<std::size_t>(format.rate) * kHoldMusicMaxSeconds;
    const std::size_t bytes = format.bits / 8, frame = bytes * format.channels;
    while (mono.size() < most) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(kAudio, 0, nullptr, &flags, nullptr, &sample);
        if (FAILED(hr))
            return mono.empty() ? failed("Windows cannot decode it", hr) : std::string(); // a damaged end
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
            return "its format changes in the middle";
        if (sample) {
            ComPtr<IMFMediaBuffer> buffer;
            BYTE *data = nullptr;
            DWORD size = 0;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)) && SUCCEEDED(buffer->Lock(&data, nullptr, &size))) {
                for (std::size_t at = 0; at + frame <= size && mono.size() < most; at += frame) {
                    float sum = 0;
                    for (UINT32 c = 0; c < format.channels; ++c)
                        sum += sample_at(data + at + c * bytes, format);
                    mono.push_back(sum / static_cast<float>(format.channels));
                }
                buffer->Unlock();
            }
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            break;
    }
    return {};
}

std::string read(const std::filesystem::path &path, std::vector<float> &mono, std::uint32_t &rate) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        return "the file is not there";
    // Linked with /DELAYLOAD: the N editions of Windows come without it.
    if (!LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) ||
        !LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        return "this Windows has no Media Foundation (install the Media Feature Pack)";
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    std::string error;
    if (SUCCEEDED(hr)) {
        error = decode(path, mono, rate);
        MFShutdown();
    } else {
        error = failed("Media Foundation did not start", hr);
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return error;
}

struct Finished {
    std::mutex mutex;
    std::deque<LoadedMusic> files;
};

// Never freed: a file may still be read when the program ends.
Finished &finished() {
    static auto *f = new Finished;
    return *f;
}

std::atomic<std::uint64_t> g_newest{0};
std::mutex g_copying;

bool same_content(const std::filesystem::path &a, const std::filesystem::path &b) {
    std::error_code ec;
    if (std::filesystem::file_size(a, ec) != std::filesystem::file_size(b, ec) || ec)
        return false;
    std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
    std::vector<char> p(1 << 16), q(1 << 16);
    while (x && y) {
        x.read(p.data(), static_cast<std::streamsize>(p.size()));
        y.read(q.data(), static_cast<std::streamsize>(q.size()));
        if (x.gcount() != y.gcount() || std::memcmp(p.data(), q.data(), static_cast<std::size_t>(x.gcount())) != 0)
            return false;
    }
    return x.eof() && y.eof();
}

// Nothing in the folder is ever replaced or deleted: it may be the only copy
// left. Another file of the same name becomes "name (2)". Copied as ".part"
// first: a copy cut short is never taken for a good one.
void copy_into(const std::filesystem::path &folder, LoadedMusic &loaded) {
    std::lock_guard<std::mutex> lock(g_copying);
    if (loaded.key != g_newest)
        return;
    std::error_code ec, ignored;
    auto copy = folder / loaded.source.filename();
    for (int n = 2; std::filesystem::exists(copy, ignored); ++n) {
        if (same_content(loaded.source, copy)) {
            loaded.path = copy;
            return;
        }
        copy = folder / (loaded.source.stem().wstring() + L" (" + std::to_wstring(n) + L")" +
                         loaded.source.extension().wstring());
    }
    auto part = copy;
    part += L".part";
    std::filesystem::create_directories(folder, ec);
    if (!ec)
        std::filesystem::copy_file(loaded.source, part, std::filesystem::copy_options::overwrite_existing, ec);
    if (!ec)
        std::filesystem::rename(part, copy, ec);
    if (ec) {
        loaded.copy_error = failed("Windows error", static_cast<HRESULT>(ec.value()));
        std::filesystem::remove(part, ignored);
    } else {
        loaded.path = copy;
    }
}

void run(LoadedMusic loaded, std::filesystem::path copy_to) {
    try {
        std::vector<float> mono;
        std::uint32_t rate = 0;
        loaded.error = read(loaded.path, mono, rate);
        if (loaded.error.empty()) {
            auto music = make_hold_music(mono, rate);
            if (music.empty())
                loaded.error = "there is nothing to hear in it";
            else
                loaded.music = std::make_shared<const std::vector<std::int16_t>>(std::move(music));
        }
        std::error_code ec;
        if (loaded.music && !copy_to.empty() && !std::filesystem::equivalent(loaded.source.parent_path(), copy_to, ec))
            copy_into(copy_to, loaded);
    } catch (const std::bad_alloc &) {
        loaded.error = "not enough memory for it";
    }
    Finished &f = finished();
    std::lock_guard<std::mutex> lock(f.mutex);
    f.files.push_back(std::move(loaded));
}

} // namespace

bool is_music_file(const std::filesystem::path &path) {
    for (const wchar_t *ext : {L".wav", L".mp3", L".m4a", L".wma", L".flac", L".aac"})
        if (_wcsicmp(path.extension().c_str(), ext) == 0)
            return true;
    return false;
}

bool music_load(const std::filesystem::path &path, std::uint64_t key, const std::filesystem::path &copy_to) {
    LoadedMusic request;
    request.key = key;
    request.source = request.path = path;
    g_newest = key;
    (void)finished(); // made on this thread
    try {
        std::thread(run, std::move(request), copy_to).detach();
    } catch (const std::system_error &) {
        return false;
    }
    return true;
}

bool music_take(LoadedMusic &loaded) {
    Finished &f = finished();
    std::lock_guard<std::mutex> lock(f.mutex);
    if (f.files.empty())
        return false;
    loaded = std::move(f.files.front());
    f.files.pop_front();
    return true;
}

} // namespace sosip
