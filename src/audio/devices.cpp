#include "audio/devices.h"

#include <cstdio>
#include <cstring>
#include <map>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>

// Defined locally (as in baresip's wasapi module) so no INITGUID
// translation-unit ordering is needed for these two GUIDs.
static const CLSID CLSID_MMDeviceEnumerator = {
    0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}};
static const IID IID_IMMDeviceEnumerator = {
    0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}};

#define DEBUG_MODULE "sosip"
#define DEBUG_LEVEL 7

#include <re.h>
#include <re_dbg.h>
#include "baresip.h"
#include "sip/runtime.h"

namespace sosip {
namespace {

std::string wide_to_utf8(const wchar_t *text) {
    if (!text || !*text)
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return {};
    std::string out(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, &out[0], n, nullptr, nullptr);
    return out;
}

// Active WASAPI endpoints straight from COM, the same enumeration the
// wasapi module runs at load time (ids are IMMDevice_GetId strings). Best
// effort: empty on failure. Works on any thread: a thread already in an
// STA (RPC_E_CHANGED_MODE) is used as it is.
std::vector<WasapiDevice> com_devices() {
    std::vector<WasapiDevice> out;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
        return out;
    const bool uninit = SUCCEEDED(hr);
    IMMDeviceEnumerator *enumerator = nullptr;
    hr = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                          IID_IMMDeviceEnumerator, reinterpret_cast<void **>(&enumerator));
    if (FAILED(hr) || !enumerator) {
        if (uninit)
            CoUninitialize();
        return out;
    }
    for (EDataFlow flow : {eCapture, eRender}) {
        IMMDeviceCollection *devices = nullptr;
        if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &devices)) ||
            !devices)
            continue;
        UINT count = 0;
        if (SUCCEEDED(devices->GetCount(&count))) {
            for (UINT i = 0; i < count; ++i) {
                IMMDevice *device = nullptr;
                LPWSTR id_w = nullptr;
                IPropertyStore *store = nullptr;
                PROPVARIANT value;
                PropVariantInit(&value);
                if (SUCCEEDED(devices->Item(i, &device)) && device &&
                    SUCCEEDED(device->GetId(&id_w)) && id_w) {
                    WasapiDevice d;
                    d.kind = flow == eCapture ? DeviceKind::Source : DeviceKind::Player;
                    d.id = wide_to_utf8(id_w);
                    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store &&
                        SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) &&
                        value.vt == VT_LPWSTR && value.pwszVal)
                        d.friendly_name = wide_to_utf8(value.pwszVal);
                    if (!d.id.empty())
                        out.push_back(std::move(d));
                }
                PropVariantClear(&value);
                if (store)
                    store->Release();
                if (device)
                    device->Release();
                if (id_w)
                    CoTaskMemFree(id_w);
            }
        }
        devices->Release();
    }
    enumerator->Release();
    if (uninit)
        CoUninitialize();
    return out;
}

std::map<std::string, std::string> friendly_names() {
    std::map<std::string, std::string> names;
    for (auto &d : com_devices())
        if (!d.friendly_name.empty())
            names.emplace(d.id, d.friendly_name);
    return names;
}

const struct list *dev_list_for(DeviceKind kind) {
    if (kind == DeviceKind::Source) {
        auto *ausrcl = baresip_ausrcl();
        const struct ausrc *ausrc = ausrcl ? ausrc_find(ausrcl, "wasapi") : nullptr;
        return ausrc ? &ausrc->dev_list : nullptr;
    }
    auto *auplayl = baresip_auplayl();
    const struct auplay *auplay = auplayl ? auplay_find(auplayl, "wasapi") : nullptr;
    return auplay ? &auplay->dev_list : nullptr;
}

} // namespace

std::vector<WasapiDevice> list_wasapi_devices() {
    std::vector<WasapiDevice> out;
    auto names = friendly_names();
    for (DeviceKind kind : {DeviceKind::Source, DeviceKind::Player}) {
        const struct list *dev_list = dev_list_for(kind);
        if (!dev_list)
            continue;
        for (struct le *le = list_head(dev_list); le; le = le->next) {
            auto *dev = static_cast<struct mediadev *>(le->data);
            if (!dev || !dev->name)
                continue;
            WasapiDevice d;
            d.kind = kind;
            d.id = dev->name;
            auto it = names.find(d.id);
            if (it != names.end())
                d.friendly_name = it->second;
            out.push_back(std::move(d));
        }
    }
    return out;
}

std::vector<WasapiDevice> enumerate_wasapi_devices() {
    return com_devices();
}

bool is_known_device(const std::string &id, DeviceKind kind) {
    if (id.empty() || id == "default")
        return false;
    const struct list *dev_list = dev_list_for(kind);
    return dev_list != nullptr && mediadev_find(dev_list, id.c_str()) != nullptr;
}

int run_list_devices(int argc, char *argv[]) {
    (void)argv;
    if (argc != 0) {
        std::fprintf(stderr, "error: --list-devices takes no arguments\n");
        std::fprintf(stderr, "usage: sosip --list-devices\n");
        return 2;
    }
    dbg_init(DBG_NONE, DBG_NONE);

    BaresipRuntime runtime;
    if (!runtime.open({"module wasapi\n", false, false, true, false})) {
        std::fprintf(stderr, "error: %s\n", runtime.error().c_str());
        return 1;
    }

    for (const auto &d : list_wasapi_devices()) {
        if (!d.friendly_name.empty())
            std::printf("%s %s (%s)\n", d.kind == DeviceKind::Source ? "src" : "play",
                        d.id.c_str(), d.friendly_name.c_str());
        else
            std::printf("%s %s\n", d.kind == DeviceKind::Source ? "src" : "play", d.id.c_str());
    }
    std::fflush(stdout);
    return 0; // runtime closes on the way out
}

} // namespace sosip
