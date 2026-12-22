#include "audio/volume.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>

#include <cmath>
#include <cstdio>

namespace sosip {
namespace {

std::wstring utf8_to_wide(const std::string &text) {
    if (text.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1)
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), n);
    return out;
}

std::string hr_text(const char *what, HRESULT hr) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
    return buf;
}

int index_of(DeviceKind kind) { return kind == DeviceKind::Source ? 0 : 1; }

} // namespace

EndpointVolumes::~EndpointVolumes() {
    reset();
    if (com_uninit_)
        CoUninitialize();
}

void EndpointVolumes::reset() {
    for (Entry &e : entries_) {
        if (e.volume)
            e.volume->Release();
        e = Entry{};
    }
}

IAudioEndpointVolume *EndpointVolumes::get(DeviceKind kind, const std::string &id, std::string &error) {
    Entry &entry = entries_[index_of(kind)];
    if (entry.valid && entry.id == id && entry.volume)
        return entry.volume;
    if (entry.volume)
        entry.volume->Release();
    entry = Entry{};
    if (!com_tried_) {
        // Kept for the object's lifetime; a thread already in an STA
        // (RPC_E_CHANGED_MODE) is used as it is.
        com_tried_ = true;
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        com_uninit_ = SUCCEEDED(hr);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
            error = hr_text("CoInitializeEx", hr);
            com_tried_ = false;
            return nullptr;
        }
    }
    IMMDeviceEnumerator *enumerator = nullptr;
    IMMDevice *device = nullptr;
    IAudioEndpointVolume *volume = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&enumerator));
    if (FAILED(hr)) {
        error = hr_text("MMDeviceEnumerator", hr);
    } else {
        hr = id.empty() ? enumerator->GetDefaultAudioEndpoint(
                              kind == DeviceKind::Source ? eCapture : eRender, eCommunications, &device)
                        : enumerator->GetDevice(utf8_to_wide(id).c_str(), &device);
        if (FAILED(hr) || !device) {
            error = id.empty() ? hr_text("default device", hr)
                               : "the device is not available (" + hr_text("GetDevice", hr) + ")";
        } else {
            hr = device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void **>(&volume));
            if (FAILED(hr) || !volume) {
                error = hr_text("IAudioEndpointVolume", hr);
                volume = nullptr;
            }
        }
    }
    if (device)
        device->Release();
    if (enumerator)
        enumerator->Release();
    if (volume) {
        entry.valid = true;
        entry.id = id;
        entry.volume = volume;
    }
    return volume;
}

bool EndpointVolumes::level(DeviceKind kind, const std::string &id, EndpointLevel &out, std::string &error) {
    IAudioEndpointVolume *v = get(kind, id, error);
    if (!v)
        return false;
    float level = 0.f;
    BOOL muted = FALSE;
    HRESULT hr = v->GetMasterVolumeLevelScalar(&level);
    if (SUCCEEDED(hr))
        hr = v->GetMute(&muted);
    if (FAILED(hr)) {
        error = hr_text("reading the volume", hr);
        reset(); // the device may be gone: resolve it again next time
        return false;
    }
    out.percent = static_cast<int>(std::lround(level * 100.f));
    out.muted = muted != FALSE;
    return true;
}

bool EndpointVolumes::set_percent(DeviceKind kind, const std::string &id, int percent, std::string &error) {
    IAudioEndpointVolume *v = get(kind, id, error);
    if (!v)
        return false;
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    if (const HRESULT hr = v->SetMasterVolumeLevelScalar(static_cast<float>(percent) / 100.f, nullptr);
        FAILED(hr)) {
        error = hr_text("setting the volume", hr);
        reset();
        return false;
    }
    return true;
}

bool EndpointVolumes::set_mute(DeviceKind kind, const std::string &id, bool muted, std::string &error) {
    IAudioEndpointVolume *v = get(kind, id, error);
    if (!v)
        return false;
    if (const HRESULT hr = v->SetMute(muted ? TRUE : FALSE, nullptr); FAILED(hr)) {
        error = hr_text("setting mute", hr);
        reset();
        return false;
    }
    return true;
}

} // namespace sosip
