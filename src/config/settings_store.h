#pragma once

#include "support/json.h"

#include <filesystem>
#include <string>
#include <vector>

namespace sosip {

// %APPDATA%\sosip\settings.json (empty path if APPDATA is unset).
std::filesystem::path default_settings_path();

struct Settings {
    bool dnd = false;          // refuse incoming calls with 480
    bool auto_answer = false;  // answer incoming calls after a second
    bool always_on_top = false; // keep the window above other programs
    bool call_sounds = true;    // ringing, connect and end signals of a call
    std::string sounds_device;  // wasapi id they are played on; empty = the account's speaker
    bool auto_record = false;   // record every call from its answer
    std::string recordings_dir; // full path; empty = %APPDATA%\sosip\recordings
    bool hold_music = true;      // a held call hears music from here
    std::string hold_music_file; // full path; empty = the built-in melody
    std::string active_account; // id of the account selected last; empty = none
    // The in-app HTTP MCP server (127.0.0.1 only).
    bool mcp_enabled = false;
    int mcp_port = 8765;             // 1024..65535
    bool mcp_require_token = false;  // Authorization: Bearer <mcp_token> needed
    std::string mcp_token;           // made on first use; empty = none yet
};

constexpr int kMcpPortMin = 1024;
constexpr int kMcpPortMax = 65535;

// {"version":1,"dnd":false,"auto_answer":false,"always_on_top":false,
//  "call_sounds":true,"sounds_device":"","auto_record":false,"recordings_dir":"","hold_music":true,"hold_music_file":"","active_account":"...","mcp_enabled":false,"mcp_port":8765,"mcp_require_token":false,"mcp_token":"..."}.
// Same rules as the other stores: a missing file is the defaults; a file
// that cannot be read as a whole is left alone and save() refuses to
// overwrite it; a known key with a wrong type keeps its default (with a
// warning); unknown keys are written back unchanged; save() replaces the
// file atomically.
class SettingsStore {
public:
    Settings settings;
    std::vector<std::string> warnings; // from the last load
    std::filesystem::path path;

    explicit SettingsStore(std::filesystem::path p = {}) : path(std::move(p)) {
        if (path.empty())
            path = default_settings_path();
    }

    bool load(std::string &error);
    bool save(std::string &error);

    std::string serialize() const;

private:
    json::Value root_; // the file's object, for unknown keys
    bool writable_ = true;
};

} // namespace sosip
