#pragma once

// Windows endpoint volume and mute (IAudioEndpointVolume) of a WASAPI
// device: system-wide, the same level the Windows mixer shows. An empty id
// is the default communications endpoint, the one baresip's wasapi module
// opens for "default".

#include "audio/devices.h"

#include <string>

struct IAudioEndpointVolume;

namespace sosip {

struct EndpointLevel {
    int percent = 0; // 0..100
    bool muted = false;
};

// One thread only (the UI thread). Keeps the endpoint interface of each
// kind between calls, so dragging a slider costs one COM call per change
// instead of creating the device enumerator, device and interface each
// time; it is created again when the id changes or after reset().
class EndpointVolumes {
public:
    EndpointVolumes() = default;
    ~EndpointVolumes();
    EndpointVolumes(const EndpointVolumes &) = delete;
    EndpointVolumes &operator=(const EndpointVolumes &) = delete;

    bool level(DeviceKind kind, const std::string &id, EndpointLevel &out, std::string &error);
    bool set_percent(DeviceKind kind, const std::string &id, int percent, std::string &error);
    bool set_mute(DeviceKind kind, const std::string &id, bool muted, std::string &error);
    // Drop the cached interfaces: the next call resolves the device again
    // (the default endpoint may have changed in Windows).
    void reset();

private:
    struct Entry {
        bool valid = false;
        std::string id;
        IAudioEndpointVolume *volume = nullptr;
    };
    IAudioEndpointVolume *get(DeviceKind kind, const std::string &id, std::string &error);

    Entry entries_[2];
    bool com_tried_ = false;
    bool com_uninit_ = false; // this object initialised COM on its thread
};

} // namespace sosip
