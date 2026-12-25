// winsock2.h must precede windows.h (pulled in by ui/control.h via
// ui/bridge.h): windows.h otherwise includes the legacy winsock.h and
// winsock2.h then redefines its types.
#include <winsock2.h>
#include <ws2tcpip.h>

#include "ui/control.h"

#include <atomic>
#include <cctype>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <bcrypt.h>
#include <d3d11.h>
#include <dxgi.h>
#include <windows.h>

#include "core/call_state.h"
#include "support/json.h"
#include "support/text.h"
#include "ui/command_queue.h"
#include "ui/http_util.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace {

namespace json = sosip::json;

constexpr int kProtocol = 1;
constexpr int kReplyTimeoutSec = 30;
constexpr DWORD kReceiveTimeoutMs = 5000;   // a client must send its request within this
constexpr std::size_t kMaxHeaderBytes = 16 * 1024;
constexpr std::size_t kMaxBodyBytes = 64 * 1024;

using Request = ControlRequest;
using RequestPtr = ControlRequestPtr;

struct ControlState {
    CommandQueue queue;
    std::mutex mutex;                        // guards the pending screenshot
    RequestPtr pending_screenshot;           // guarded by mutex
    std::string pending_screenshot_path;     // guarded by mutex
    std::atomic<bool> stop_requested{false};
    std::thread thread;
    HWND hwnd = nullptr;
    std::string token;
    std::filesystem::path control_file;
};

ControlState g_control;

std::string error_body(const std::string &error, const std::string &fix) {
    return std::string("{\"ok\":false,\"error\":") + json::quote(error) +
           ",\"fix\":" + json::quote(fix) + "}";
}

void reply(const RequestPtr &request, int status, std::string body) {
    g_control.queue.reply(request, status, std::move(body));
}

void reply_error(const RequestPtr &request, const std::string &error, const std::string &fix) {
    reply(request, 400, error_body(error, fix));
}

std::string arg_string(const Request &request, const char *key) {
    std::string out;
    request.args.get_string(key, out);
    return out;
}

// ---- PNG capture (uncompressed zlib, no compression library needed) --------

std::uint32_t crc32_update(std::uint32_t crc, const unsigned char *data, std::size_t len) {
    static std::uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    crc ^= 0xffffffffu;
    for (std::size_t i = 0; i < len; ++i)
        crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
    return crc ^ 0xffffffffu;
}

void png_chunk(std::ofstream &out, const char *type, const unsigned char *data, std::size_t len) {
    const std::uint32_t length = static_cast<std::uint32_t>(len);
    const unsigned char hdr[4] = {static_cast<unsigned char>(length >> 24),
                                  static_cast<unsigned char>(length >> 16),
                                  static_cast<unsigned char>(length >> 8),
                                  static_cast<unsigned char>(length)};
    out.write(reinterpret_cast<const char *>(hdr), 4);
    out.write(type, 4);
    if (len)
        out.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(len));
    std::uint32_t crc = crc32_update(0, reinterpret_cast<const unsigned char *>(type), 4);
    crc = crc32_update(crc, data, len);
    const unsigned char crcb[4] = {static_cast<unsigned char>(crc >> 24),
                                   static_cast<unsigned char>(crc >> 16),
                                   static_cast<unsigned char>(crc >> 8),
                                   static_cast<unsigned char>(crc)};
    out.write(reinterpret_cast<const char *>(crcb), 4);
}

// pixels: tightly packed RGBA, top-down. Alpha is written as opaque: the
// back buffer's alpha is whatever the renderer left there.
bool write_png_rgba(const std::string &path, int w, int h,
                    const std::vector<unsigned char> &pixels) {
    std::ofstream out(sosip::path_from_utf8(path),
                      std::ios::binary); // the path arrives as UTF-8 JSON
    if (!out)
        return false;
    static const unsigned char sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    out.write(reinterpret_cast<const char *>(sig), 8);
    unsigned char ihdr[13] = {};
    ihdr[0] = static_cast<unsigned char>(w >> 24);
    ihdr[1] = static_cast<unsigned char>(w >> 16);
    ihdr[2] = static_cast<unsigned char>(w >> 8);
    ihdr[3] = static_cast<unsigned char>(w);
    ihdr[4] = static_cast<unsigned char>(h >> 24);
    ihdr[5] = static_cast<unsigned char>(h >> 16);
    ihdr[6] = static_cast<unsigned char>(h >> 8);
    ihdr[7] = static_cast<unsigned char>(h);
    ihdr[8] = 8; // bit depth
    ihdr[9] = 6; // colour type RGBA
    png_chunk(out, "IHDR", ihdr, 13);
    // Raw scanlines: filter byte 0 + RGBA.
    const std::size_t stride = static_cast<std::size_t>(w) * 4;
    std::vector<unsigned char> raw(static_cast<std::size_t>(h) * (1 + stride));
    for (int y = 0; y < h; ++y) {
        unsigned char *dst = raw.data() + static_cast<std::size_t>(y) * (1 + stride);
        dst[0] = 0;
        std::memcpy(dst + 1, pixels.data() + static_cast<std::size_t>(y) * stride, stride);
        for (int x = 0; x < w; ++x)
            dst[1 + x * 4 + 3] = 255;
    }
    // zlib stream of stored (uncompressed) DEFLATE blocks, max 65535 bytes each.
    std::vector<unsigned char> z;
    z.push_back(0x78);
    z.push_back(0x01);
    std::size_t offset = 0;
    while (offset < raw.size()) {
        const std::size_t block = std::min<std::size_t>(65535, raw.size() - offset);
        const bool last = offset + block >= raw.size();
        z.push_back(last ? 1 : 0);
        const std::uint16_t len = static_cast<std::uint16_t>(block);
        z.push_back(static_cast<unsigned char>(len & 0xff));
        z.push_back(static_cast<unsigned char>(len >> 8));
        z.push_back(static_cast<unsigned char>(~len & 0xff));
        z.push_back(static_cast<unsigned char>(~(len >> 8) & 0xff));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
                 raw.begin() + static_cast<std::ptrdiff_t>(offset + block));
        offset += block;
    }
    // Adler-32 of the uncompressed stream.
    std::uint32_t a = 1, b = 0;
    for (unsigned char byte : raw) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    const std::uint32_t adler = (b << 16) | a;
    z.push_back(static_cast<unsigned char>(adler >> 24));
    z.push_back(static_cast<unsigned char>(adler >> 16));
    z.push_back(static_cast<unsigned char>(adler >> 8));
    z.push_back(static_cast<unsigned char>(adler));
    png_chunk(out, "IDAT", z.data(), z.size());
    png_chunk(out, "IEND", nullptr, 0);
    return out.good();
}

std::string hr_text(const char *stage, HRESULT hr) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s failed (HRESULT 0x%08lx)", stage,
                  static_cast<unsigned long>(hr));
    return buf;
}

// Read the swap-chain back buffer (before Present) into a PNG. BitBlt cannot
// see a DX11 surface, so copy through a staging texture and Map it.
// Returns "" on success, else the failing step and its cause.
std::string capture_dx11_png(ID3D11Device *device, ID3D11DeviceContext *context,
                             IDXGISwapChain *swap_chain, const std::string &path) {
    if (!device || !context || !swap_chain)
        return "no DirectX device or swap chain";
    ID3D11Texture2D *back = nullptr;
    const HRESULT hr_buf = swap_chain->GetBuffer(0, IID_PPV_ARGS(&back));
    if (FAILED(hr_buf) || !back)
        return hr_text("GetBuffer", hr_buf);
    D3D11_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);
    const bool rgba = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                      desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                      desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    if ((!rgba && !bgra) || desc.Width == 0 || desc.Height == 0) {
        back->Release();
        return "unsupported back buffer: format " + std::to_string(desc.Format) + ", " +
               std::to_string(desc.Width) + "x" + std::to_string(desc.Height);
    }
    D3D11_TEXTURE2D_DESC staging = desc;
    staging.Usage = D3D11_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging.MiscFlags = 0;
    ID3D11Texture2D *stage = nullptr;
    const HRESULT hr_tex = device->CreateTexture2D(&staging, nullptr, &stage);
    if (FAILED(hr_tex) || !stage) {
        back->Release();
        return hr_text("CreateTexture2D", hr_tex);
    }
    context->CopyResource(stage, back);
    back->Release();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr_map = context->Map(stage, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr_map)) {
        stage->Release();
        return hr_text("Map", hr_map);
    }
    const std::size_t stride = static_cast<std::size_t>(desc.Width) * 4;
    std::vector<unsigned char> pixels(stride * desc.Height);
    for (UINT y = 0; y < desc.Height; ++y) {
        const auto *src = static_cast<const unsigned char *>(mapped.pData) +
                          static_cast<std::size_t>(y) * mapped.RowPitch;
        unsigned char *dst = pixels.data() + static_cast<std::size_t>(y) * stride;
        std::memcpy(dst, src, stride);
        if (bgra)
            for (std::size_t x = 0; x < stride; x += 4)
                std::swap(dst[x], dst[x + 2]);
    }
    context->Unmap(stage, 0);
    stage->Release();
    if (!write_png_rgba(path, static_cast<int>(desc.Width), static_cast<int>(desc.Height), pixels))
        return "cannot write the PNG file " + path;
    return {};
}

// ---- Command execution (UI thread) ----------------------------------------

void execute(const RequestPtr &request, UiState &ui) {
    const std::string &cmd = request->command;
    if (cmd == "status") {
        reply(request, 200, "{\"ok\":true," + bridge_status_json(ui).substr(1));
        return;
    }
    if (cmd == "set_tab") {
        const std::string tab = arg_string(*request, "tab");
        if (tab == "phone") {
            bridge_set_tab(ui, ui::Tab::Phone);
        } else if (tab == "history") {
            bridge_set_tab(ui, ui::Tab::History);
        } else if (tab == "contacts") {
            bridge_set_tab(ui, ui::Tab::Contacts);
        } else if (tab == "account") {
            bridge_set_tab(ui, ui::Tab::Account);
        } else if (tab == "logs") {
            bridge_set_tab(ui, ui::Tab::Logs);
        } else {
            reply_error(request, "unknown tab: " + tab, "use phone, history, contacts, account or logs");
            return;
        }
        reply(request, 200, "{\"ok\":true,\"tab\":" + json::quote(tab) + "}");
        return;
    }
    if (cmd == "set_number") {
        std::string number;
        if (!request->args.get_string("number", number)) {
            reply_error(request, "set_number needs \"number\" (a string)", "pass {\"number\": \"...\"}");
            return;
        }
        bridge_set_number(ui, number);
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "dial") {
        const std::string key = arg_string(*request, "key");
        const std::size_t index =
            key.size() == 1 ? std::string_view("123456789*0#").find(key[0]) : std::string_view::npos;
        if (index == std::string_view::npos) {
            reply_error(request, "unknown dial key: " + key, "use one of 1-9, *, 0, #");
            return;
        }
        if (const std::string why = bridge_press_dial(ui, static_cast<int>(index)); !why.empty()) {
            reply_error(request, "dial " + key + " did nothing: " + why, "app_status shows the call state");
            return;
        }
        reply(request, 200, "{\"ok\":true,\"key\":" + json::quote(key) + "}");
        return;
    }
    if (cmd == "press") {
        const std::string action = arg_string(*request, "action");
        static const char *const kActions[] = {"call", "hangup", "mute", "accept", "reject",
                                               "plus", "backspace", "clear",
                                               "dnd", "aa", "hold", "rec"};
        if (std::none_of(std::begin(kActions), std::end(kActions),
                         [&action](const char *a) { return action == a; })) {
            reply_error(request, "unknown action: " + action,
                        "use call, hangup, mute, accept, reject, backspace (R), plus, clear (C), "
                        "dnd, aa, hold or rec");
            return;
        }
        if (const std::string why = bridge_press_action(ui, action); !why.empty()) {
            reply_error(request, action + " is not available: " + why,
                        "app_status shows the call state; app_log the reason");
            return;
        }
        reply(request, 200, "{\"ok\":true,\"action\":" + json::quote(action) + "}");
        return;
    }
    if (cmd == "select_account") {
        int index = -1;
        if (!request->args.get_int("index", index, 0, 1000000)) {
            reply_error(request, "select_account needs \"index\" (a non-negative integer)",
                        "status lists the accounts");
            return;
        }
        if (const std::string why = select_account_index(ui, index); !why.empty()) {
            reply_error(request, "cannot select account " + std::to_string(index) + ": " + why,
                        "status lists the accounts and the call state");
            return;
        }
        reply(request, 200, "{\"ok\":true,\"index\":" + std::to_string(index) + "}");
        return;
    }
    if (cmd == "log") {
        int lines = 50;
        if (request->args.find("lines") && !request->args.get_int("lines", lines, 1, 200)) {
            reply_error(request, "lines out of range", "use 1-200");
            return;
        }
        std::string body = "{\"ok\":true,\"lines\":[";
        bool first = true;
        for (const std::string &line : bridge_log_tail(ui, lines)) {
            if (!first)
                body += ",";
            first = false;
            body += json::quote(line);
        }
        body += "]}";
        reply(request, 200, body);
        return;
    }
    if (cmd == "clear_logs") {
        bridge_clear_logs(ui);
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "history") {
        reply(request, 200, "{\"ok\":true," + bridge_history_json(ui).substr(1));
        return;
    }
    if (cmd == "history_search") {
        std::string query;
        if (!request->args.get_string("query", query)) {
            reply_error(request, "history_search needs \"query\" (a string)",
                        "pass {\"query\": \"...\"}; an empty string clears the search");
            return;
        }
        bridge_history_search(ui, query);
        reply(request, 200, "{\"ok\":true,\"query\":" + json::quote(query) + "}");
        return;
    }
    if (cmd == "history_action") {
        // The same code paths as the mouse and the right-click menu.
        const std::string action = arg_string(*request, "action");
        int index = -1;
        if (action != "clear" && !request->args.get_int("index", index, 0, 1000000)) {
            reply_error(request, "history_action needs \"index\" (a row of the history command)",
                        "history lists the rows shown, with their index");
            return;
        }
        if (const std::string why = bridge_history_action(ui, index, action); !why.empty()) {
            reply_error(request, "history " + action + " did nothing: " + why,
                        "use click, double_click, menu, call, copy, add_contact, play, show_recording, "
                        "delete_recording, delete or clear; "
                        "history lists the rows");
            return;
        }
        reply(request, 200, "{\"ok\":true,\"action\":" + json::quote(action) + "}");
        return;
    }
    if (cmd == "recording_settings") {
        // {"enabled": bool, "folder": "<full path>" | ""}
        const json::Value *enabled = request->args.find("enabled");
        const json::Value *folder = request->args.find("folder");
        if ((!enabled && !folder) || (enabled && enabled->type != json::Value::Type::Bool) ||
            (folder && folder->type != json::Value::Type::String)) {
            reply_error(request, "recording_settings needs \"enabled\" (true/false) and/or \"folder\" (a string)",
                        "e.g. {\"enabled\": true}; folder \"\" is the default one");
            return;
        }
        std::string path;
        if (folder)
            request->args.get_string("folder", path);
        if (const std::string why = bridge_recording_settings(ui, enabled ? (enabled->boolean ? 1 : 0) : -1,
                                                              folder ? &path : nullptr);
            !why.empty()) {
            reply_error(request, "recording settings not changed: " + why, "name an existing folder by its full path");
            return;
        }
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "hold_music") {
        // {"enabled": bool, "file": "<full path>" | ""} or {"listen": bool}
        if (const json::Value *on = request->args.find("listen"); on && on->type == json::Value::Type::Bool) {
            if (const std::string why = bridge_listen(ui, on->boolean); !why.empty())
                reply_error(request, "not played: " + why, "listen between calls");
            else
                reply(request, 200, "{\"ok\":true}");
            return;
        }
        const json::Value *enabled = request->args.find("enabled");
        const json::Value *file = request->args.find("file");
        if ((!enabled && !file) || (enabled && enabled->type != json::Value::Type::Bool) ||
            (file && file->type != json::Value::Type::String)) {
            reply_error(request, "hold_music needs \"enabled\" (true/false) and/or \"file\" (a string)",
                        "e.g. {\"enabled\": true}; file \"\" is the built-in melody");
            return;
        }
        std::string path;
        if (file)
            request->args.get_string("file", path);
        if (const std::string why = bridge_hold_music(ui, enabled ? (enabled->boolean ? 1 : 0) : -1,
                                                      file ? &path : nullptr);
            !why.empty()) {
            reply_error(request, "hold music not changed: " + why, "name an existing music file");
            return;
        }
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "level") {
        // {"device": "speaker"|"mic", "percent": 0-100, "mute": bool}
        const std::string device = arg_string(*request, "device");
        int percent = -1;
        int mute = -1;
        if (request->args.find("percent") && !request->args.get_int("percent", percent, 0, 100)) {
            reply_error(request, "percent must be an integer 0-100", "pass {\"percent\": 50}");
            return;
        }
        if (const json::Value *m = request->args.find("mute")) {
            if (m->type != json::Value::Type::Bool) {
                reply_error(request, "mute must be true or false", "pass a JSON boolean");
                return;
            }
            mute = m->boolean ? 1 : 0;
        }
        if (const std::string why = bridge_set_level(ui, device, percent, mute); !why.empty()) {
            reply_error(request, "level did nothing: " + why,
                        "device is speaker or mic; status shows the levels");
            return;
        }
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "devices") {
        reply(request, 200, "{\"ok\":true," + bridge_devices_json(ui).substr(1));
        return;
    }
    if (cmd == "set_device") {
        // {"device": "mic"|"speaker"|"sounds", "index": N (0 = Default)} or {"device":..., "id": "..."}
        const std::string device = arg_string(*request, "device");
        int index = -1;
        std::string id;
        const bool has_index = request->args.find("index") != nullptr;
        if (has_index && !request->args.get_int("index", index, 0, 1000)) {
            reply_error(request, "index must be an integer >= 0", "devices lists the indexes");
            return;
        }
        if (!has_index && !request->args.get_string("id", id)) {
            reply_error(request, "set_device needs \"index\" or \"id\"",
                        "pass {\"device\": \"mic\", \"index\": 1}");
            return;
        }
        if (const std::string why = bridge_set_device(ui, device, has_index ? index : -1, id);
            !why.empty()) {
            reply_error(request, "set_device did nothing: " + why, "devices lists what there is");
            return;
        }
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "accounts") {
        reply(request, 200, "{\"ok\":true," + bridge_accounts_json(ui).substr(1));
        return;
    }
    if (cmd == "account_action") {
        const std::string action = arg_string(*request, "action");
        int index = -1;
        if (action != "new" && !request->args.get_int("index", index, 0, 1000000)) {
            reply_error(request, "account_action needs \"index\" (a row of the accounts command)",
                        "accounts lists them, with their index");
            return;
        }
        if (const std::string why = bridge_account_action(ui, index, action); !why.empty()) {
            reply_error(request, "account " + action + " did nothing: " + why,
                        "use use, edit, delete, menu or new; accounts lists them");
            return;
        }
        reply(request, 200, "{\"ok\":true,\"action\":" + json::quote(action) + "}");
        return;
    }
    if (cmd == "account_card") {
        // {"login": "...", ..., "port": 5060, "submit": true | "cancel": true}
        std::vector<std::pair<std::string, std::string>> fields;
        std::string finish;
        for (const auto &[key, value] : request->args.object) {
            if (key == "submit" || key == "cancel") {
                if (value.type != json::Value::Type::Bool) {
                    reply_error(request, "\"" + key + "\" must be true or false", "pass a JSON boolean");
                    return;
                }
                if (value.boolean)
                    finish = finish.empty() ? key : "both";
            } else if (value.type == json::Value::Type::String) {
                fields.emplace_back(key, value.str);
            } else if (value.type == json::Value::Type::Number && value.integer) {
                fields.emplace_back(key, std::to_string(value.int_value));
            } else {
                reply_error(request, "account field \"" + key + "\" must be text or a whole number",
                            "display_name, login, server, port, transport, auth_user, regint, password");
                return;
            }
        }
        if (finish == "both") {
            reply_error(request, "account_card takes submit or cancel, not both", "pick one");
            return;
        }
        if (const std::string why = bridge_account_card(ui, fields, finish); !why.empty()) {
            reply_error(request, "account card: " + why,
                        "accounts shows the card and its error; account_action new opens one");
            return;
        }
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "mcp_settings") {
        // {"enabled": bool, "port": 1024-65535, "require_token": bool, "regenerate_token": true}
        int enabled = -1, require_token = -1, port = -1;
        bool regenerate = false;
        for (const auto &[key, value] : request->args.object) {
            if (key == "enabled" || key == "require_token" || key == "regenerate_token") {
                if (value.type != json::Value::Type::Bool) {
                    reply_error(request, "\"" + key + "\" must be true or false", "pass a JSON boolean");
                    return;
                }
                if (key == "enabled")
                    enabled = value.boolean ? 1 : 0;
                else if (key == "require_token")
                    require_token = value.boolean ? 1 : 0;
                else
                    regenerate = value.boolean;
            } else if (key == "port") {
                if (!request->args.get_int("port", port, 1024, 65535)) {
                    reply_error(request, "port must be an integer 1024-65535", "pass {\"port\": 8765}");
                    return;
                }
            } else {
                reply_error(request, "unknown mcp_settings key: " + key,
                            "use enabled, port, require_token, regenerate_token");
                return;
            }
        }
        std::string body;
        if (const std::string why = bridge_mcp_settings(ui, enabled, port, require_token, regenerate, body);
            !why.empty()) {
            reply_error(request, "mcp_settings did nothing: " + why, "status shows the MCP server settings");
            return;
        }
        reply(request, 200, "{\"ok\":true," + body.substr(1));
        return;
    }
    if (cmd == "mcp_restart") {
        bridge_mcp_restart(ui);
        reply(request, 200, "{\"ok\":true,\"restarting\":true}");
        return;
    }
    if (cmd == "contacts") {
        reply(request, 200, "{\"ok\":true," + bridge_contacts_json(ui).substr(1));
        return;
    }
    if (cmd == "contacts_search") {
        std::string query;
        if (!request->args.get_string("query", query)) {
            reply_error(request, "contacts_search needs \"query\" (a string)",
                        "pass {\"query\": \"...\"}; an empty string clears the search");
            return;
        }
        bridge_contacts_search(ui, query);
        reply(request, 200, "{\"ok\":true,\"query\":" + json::quote(query) + "}");
        return;
    }
    if (cmd == "contacts_action") {
        // The same code paths as the mouse and the right-click menu.
        const std::string action = arg_string(*request, "action");
        int index = -1;
        if (action != "new" && !request->args.get_int("index", index, 0, 1000000)) {
            reply_error(request, "contacts_action needs \"index\" (a row of the contacts command)",
                        "contacts lists the rows shown, with their index");
            return;
        }
        if (const std::string why = bridge_contacts_action(ui, index, action); !why.empty()) {
            reply_error(request, "contacts " + action + " did nothing: " + why,
                        "use click, double_click, menu, call, copy, edit, delete or new; "
                        "contacts lists the rows");
            return;
        }
        reply(request, 200, "{\"ok\":true,\"action\":" + json::quote(action) + "}");
        return;
    }
    if (cmd == "contact_card") {
        // {"name": "...", ..., "starred": bool, "submit": true | "cancel": true}
        std::vector<std::pair<std::string, std::string>> fields;
        int starred = -1;
        std::string finish;
        for (const auto &[key, value] : request->args.object) {
            if (key == "starred" || key == "submit" || key == "cancel") {
                if (value.type != json::Value::Type::Bool) {
                    reply_error(request, "\"" + key + "\" must be true or false", "pass a JSON boolean");
                    return;
                }
                if (key == "starred")
                    starred = value.boolean ? 1 : 0;
                else if (value.boolean)
                    finish = finish.empty() ? key : "both";
            } else if (value.type == json::Value::Type::String) {
                fields.emplace_back(key, value.str);
            } else {
                reply_error(request, "contact field \"" + key + "\" must be a string",
                            "name or number");
                return;
            }
        }
        if (finish == "both") {
            reply_error(request, "contact_card takes submit or cancel, not both", "pick one");
            return;
        }
        if (const std::string why = bridge_contact_card(ui, fields, starred, finish); !why.empty()) {
            reply_error(request, "contact card: " + why,
                        "contacts shows the card and its error; contacts_action new opens one");
            return;
        }
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "layout") {
        // Read-only: element boxes for layout checks.
        std::vector<std::string> ids;
        if (const json::Value *list = request->args.find("ids"); list && list->type == json::Value::Type::Array)
            for (const json::Value &v : list->array)
                if (v.type == json::Value::Type::String)
                    ids.push_back(v.str);
        reply(request, 200, "{\"ok\":true,\"boxes\":" + bridge_layout_json(ui, ids) + "}");
        return;
    }
    if (cmd == "mouse") {
        // Pointer input fed to RmlUi in-process: posted WM_* mouse messages
        // lose their hover to the WM_MOUSELEAVE that TrackMouseEvent queues
        // when the real cursor is elsewhere.
        int x = -1, y = -1, button = 0, clicks = 1;
        if (!request->args.get_int("x", x, 0, 100000) || !request->args.get_int("y", y, 0, 100000) ||
            (request->args.find("button") && !request->args.get_int("button", button, 0, 2)) ||
            (request->args.find("clicks") && !request->args.get_int("clicks", clicks, 1, 2))) {
            reply_error(request, "mouse needs \"x\", \"y\" (client pixels), optional \"button\" 0-2, \"clicks\" 1-2 "
                                 "and \"phase\" click|down|move|up",
                        "the screenshot shows the client area in the same pixels");
            return;
        }
        std::string phase = arg_string(*request, "phase");
        if (phase.empty())
            phase = "click";
        if (const std::string why = bridge_mouse(ui, x, y, button, clicks, phase); !why.empty()) {
            reply_error(request, "mouse did nothing: " + why, "use a point inside the screenshot");
            return;
        }
        reply(request, 200, "{\"ok\":true}");
        return;
    }
    if (cmd == "screenshot") {
        const std::string path = arg_string(*request, "path");
        if (path.empty()) {
            reply_error(request, "screenshot needs \"path\"", "pass {\"path\": \"<new .png file>\"}");
            return;
        }
        RequestPtr previous;
        {
            std::lock_guard<std::mutex> lock(g_control.mutex);
            previous = std::move(g_control.pending_screenshot);
            g_control.pending_screenshot_path = path;
            g_control.pending_screenshot = request;
        }
        if (previous)
            reply_error(previous, "screenshot replaced by a newer request", "retry");
        return; // completed by control_capture_pending after the next render
    }
    reply_error(request, "unknown command: " + cmd,
                "use status, devices, set_device, set_tab, set_number, dial, press, select_account, log, clear_logs, "
                "history, history_search, history_action, contacts, contacts_search, contacts_action, "
                "contact_card, level, recording_settings, hold_music, accounts, account_action, account_card, mcp_settings, mcp_restart, "
                "mouse or screenshot");
}

// ---- Server thread ---------------------------------------------------------

// 128 bits from the system CSPRNG, as hex.
std::string make_token() {
    unsigned char bytes[16] = {};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return {};
    std::string out;
    char buf[3];
    for (unsigned char b : bytes) {
        std::snprintf(buf, sizeof(buf), "%02x", b);
        out += buf;
    }
    return out;
}

std::filesystem::path appdata_dir() {
    wchar_t buf[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return {};
    return std::filesystem::path(buf) / "sosip";
}

void handle_client(SOCKET sock) {
    const DWORD timeout = kReceiveTimeoutMs;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout),
               sizeof(timeout));
    HttpMessage message;
    switch (http_read_request(sock, g_control.stop_requested, kReceiveTimeoutMs, kMaxHeaderBytes,
                              kMaxBodyBytes, message)) {
    case HttpReadResult::Ok: break;
    case HttpReadResult::TooLarge:
        http_send_reply(sock, 413, "application/json", error_body("request too large", "send a smaller request"));
        return;
    case HttpReadResult::Bad:
        http_send_reply(sock, 400, "application/json", error_body("bad HTTP request", "send a valid HTTP request"));
        return;
    case HttpReadResult::Closed:
        return;
    }
    if (g_control.token.empty() || message.header("Authorization") != "Bearer " + g_control.token) {
        http_send_reply(sock, 401, "application/json", "{}");
        return;
    }
    json::Value root;
    std::string parse_error;
    std::string command, args_text;
    if (!json::parse(message.body, root, parse_error) || root.type != json::Value::Type::Object ||
        !root.get_string("command", command)) {
        http_send_reply(sock, 400, "application/json",
                        error_body("body must be {\"command\": ..., \"args_json\": ...}",
                                   "send JSON as the MCP client does"));
        return;
    }
    json::Value args;
    args.type = json::Value::Type::Object;
    if (root.get_string("args_json", args_text) && !args_text.empty() &&
        (!json::parse(args_text, args, parse_error) || args.type != json::Value::Type::Object)) {
        http_send_reply(sock, 400, "application/json",
                        error_body("args_json is not a JSON object: " + parse_error,
                                   "pass the arguments as a JSON object string"));
        return;
    }
    int status = 0;
    std::string body;
    control_run(command, args, status, body);
    http_send_reply(sock, status, "application/json", body);
}

void write_control_file(unsigned short port) {
    std::error_code ec;
    std::filesystem::create_directories(g_control.control_file.parent_path(), ec);
    const std::filesystem::path tmp = g_control.control_file.wstring() + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << "{\"protocol\":" << kProtocol << ",\"port\":" << port
            << ",\"token\":" << json::quote(g_control.token) << ",\"pid\":" << GetCurrentProcessId()
            << "}\n";
    }
    MoveFileExW(tmp.c_str(), g_control.control_file.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

void server_loop() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        return;
    SOCKET listen_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_socket == INVALID_SOCKET) {
        WSACleanup();
        return;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0; // ephemeral
    sockaddr_in bound{};
    int bound_len = sizeof(bound);
    if (bind(listen_socket, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0 ||
        listen(listen_socket, 4) != 0 ||
        getsockname(listen_socket, reinterpret_cast<sockaddr *>(&bound), &bound_len) != 0) {
        closesocket(listen_socket);
        WSACleanup();
        return;
    }
    write_control_file(ntohs(bound.sin_port));
    while (!g_control.stop_requested.load()) {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(listen_socket, &read_set);
        timeval tv{0, 250000};
        if (select(0, &read_set, nullptr, nullptr, &tv) <= 0)
            continue;
        SOCKET client = accept(listen_socket, nullptr, nullptr);
        if (client != INVALID_SOCKET) {
            handle_client(client);
            closesocket(client);
        }
    }
    closesocket(listen_socket);
    std::error_code ignored;
    std::filesystem::remove(g_control.control_file, ignored);
    WSACleanup();
}

} // namespace

bool control_start(UiState &ui, HWND hwnd) {
    (void)ui;
    g_control.hwnd = hwnd;
    g_control.token = make_token();
    if (g_control.token.empty()) {
        std::fprintf(stderr, "sosip: control channel disabled: no random token\n");
        return false;
    }
    const auto dir = appdata_dir();
    if (dir.empty()) {
        std::fprintf(stderr, "sosip: control channel disabled: APPDATA is not set\n");
        return false;
    }
    g_control.control_file = dir / "control.json";
    g_control.stop_requested = false;
    g_control.queue.start();
    g_control.thread = std::thread(server_loop);
    return true;
}

void control_stop(UiState &ui) {
    (void)ui;
    g_control.stop_requested = true;
    g_control.queue.stop();
    if (g_control.thread.joinable())
        g_control.thread.join();
    std::lock_guard<std::mutex> lock(g_control.mutex);
    g_control.pending_screenshot.reset();
}

void control_run(const std::string &command, const sosip::json::Value &args, int &status, std::string &body,
                 const std::atomic<bool> *cancel) {
    auto request = std::make_shared<Request>();
    request->command = command;
    request->args = args;
    if (request->args.type != json::Value::Type::Object)
        request->args.type = json::Value::Type::Object;
    g_control.queue.push(request);
    if (g_control.hwnd)
        PostMessageW(g_control.hwnd, WM_NULL, 0, 0); // wake the UI loop now
    switch (g_control.queue.wait(request, std::chrono::seconds(kReplyTimeoutSec), cancel)) {
    case CommandQueue::Outcome::Done:
        status = request->status;
        body = request->body;
        break;
    case CommandQueue::Outcome::Stopped:
        status = 503;
        body = error_body("the window or the server is closing", "app_status again later");
        break;
    case CommandQueue::Outcome::TimedOut:
        status = 504;
        body = error_body("control request timed out", "try again; app_log shows what the window is doing");
        break;
    }
}

void control_process(UiState &ui) {
    while (RequestPtr request = g_control.queue.take()) {
        try {
            execute(request, ui); // screenshot defers its reply to control_capture_pending
        } catch (const std::exception &e) {
            reply_error(request, std::string("internal error: ") + e.what(), "app_log may say more");
        }
    }
}

void control_fail_pending_capture(const char *reason) {
    RequestPtr request;
    {
        std::lock_guard<std::mutex> lock(g_control.mutex);
        request = std::move(g_control.pending_screenshot);
        g_control.pending_screenshot_path.clear();
    }
    if (request)
        reply_error(request, std::string("screenshot not taken: ") + reason,
                    "restore the window, then retry");
}

void control_capture_pending(ID3D11Device *device, ID3D11DeviceContext *context,
                             IDXGISwapChain *swap_chain) {
    RequestPtr request;
    std::string path;
    {
        std::lock_guard<std::mutex> lock(g_control.mutex);
        if (!g_control.pending_screenshot)
            return;
        request = std::move(g_control.pending_screenshot);
        path = std::move(g_control.pending_screenshot_path);
        g_control.pending_screenshot_path.clear();
    }
    if (g_control.queue.abandoned(request))
        return; // told that it failed: no file may appear now
    const std::string error = capture_dx11_png(device, context, swap_chain, path);
    if (error.empty())
        reply(request, 200, "{\"ok\":true,\"path\":" + json::quote(path) + "}");
    else
        reply_error(request, "screenshot capture failed: " + error,
                    "the error names the failing step; app_log may say more");
}
