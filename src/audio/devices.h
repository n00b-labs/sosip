#pragma once

#include <string>
#include <vector>

// WASAPI device enumeration, independent of any UI.
// Device IDs are the opaque IMMDevice_GetId strings stored in
// mediadev->name by the wasapi module; friendly names, when available,
// are keyed by the same ID string. Callers must have loaded the wasapi
// module (conf_modules) before calling these: the lists are empty
// until then.
namespace sosip {

enum class DeviceKind { Source, Player };

struct WasapiDevice {
    DeviceKind kind = DeviceKind::Source;
    std::string id;
    std::string friendly_name; // empty when the name lookup failed
};

// Enumerate active WASAPI devices: sources first, then players.
std::vector<WasapiDevice> list_wasapi_devices();

// The same list read from COM directly: needs no baresip, works on any
// thread and sees devices plugged in after the wasapi module loaded (the
// wasapi module opens a device by its id, not from its own list).
std::vector<WasapiDevice> enumerate_wasapi_devices();

// True when id appears in the enumerated dev_list for the given kind.
// "default" is not a device ID and returns false.
bool is_known_device(const std::string &id, DeviceKind kind);

// Minimal-init "--list-devices" mode. Returns 0 on success, 2 on bad
// arguments, 1 on initialisation failure.
int run_list_devices(int argc, char *argv[]);

} // namespace sosip
