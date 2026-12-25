#include "config/settings_store.h"

#include "config/store.h"

#include <fstream>
#include <sstream>

#include <windows.h>

namespace sosip {

std::filesystem::path default_settings_path() {
    const auto accounts = default_accounts_path();
    return accounts.empty() ? std::filesystem::path() : accounts.parent_path() / "settings.json";
}

bool SettingsStore::load(std::string &error) {
    settings = Settings{};
    warnings.clear();
    root_ = json::Value{};
    root_.type = json::Value::Type::Object;
    writable_ = false;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        writable_ = true;
        return true;
    }
    std::string text;
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            error = "cannot read the settings file";
            return false;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }
    json::Value root;
    std::string parse_error;
    if (!json::parse(text, root, parse_error)) {
        error = "settings file is corrupt (invalid JSON: " + parse_error + ")";
        return false;
    }
    const json::Value *version = root.find("version");
    if (root.type != json::Value::Type::Object || !version ||
        version->type != json::Value::Type::Number || !version->integer || version->int_value != 1) {
        error = "settings file is corrupt (bad schema)";
        return false;
    }
    const auto read_bool = [&](const char *key, bool &out) {
        if (const json::Value *v = root.find(key)) {
            if (v->type == json::Value::Type::Bool)
                out = v->boolean;
            else
                warnings.push_back(std::string("\"") + key + "\" is not true/false; using the default");
        }
    };
    read_bool("dnd", settings.dnd);
    read_bool("auto_answer", settings.auto_answer);
    read_bool("always_on_top", settings.always_on_top);
    read_bool("call_sounds", settings.call_sounds);
    if (root.find("sounds_device") && !root.get_string("sounds_device", settings.sounds_device))
        warnings.push_back("\"sounds_device\" is not a string; ignored");
    read_bool("auto_record", settings.auto_record);
    if (root.find("recordings_dir") && !root.get_string("recordings_dir", settings.recordings_dir))
        warnings.push_back("\"recordings_dir\" is not a string; ignored");
    read_bool("hold_music", settings.hold_music);
    if (root.find("hold_music_file") && !root.get_string("hold_music_file", settings.hold_music_file))
        warnings.push_back("\"hold_music_file\" is not a string; ignored");
    if (root.find("active_account") && !root.get_string("active_account", settings.active_account))
        warnings.push_back("\"active_account\" is not a string; ignored");
    read_bool("mcp_enabled", settings.mcp_enabled);
    read_bool("mcp_require_token", settings.mcp_require_token);
    if (root.find("mcp_port") && !root.get_int("mcp_port", settings.mcp_port, kMcpPortMin, kMcpPortMax)) {
        settings.mcp_port = Settings{}.mcp_port;
        warnings.push_back("\"mcp_port\" is not a port 1024-65535; using 8765");
    }
    if (root.find("mcp_token") && !root.get_string("mcp_token", settings.mcp_token))
        warnings.push_back("\"mcp_token\" is not a string; ignored");
    root_ = std::move(root);
    writable_ = true;
    return true;
}

std::string SettingsStore::serialize() const {
    using json::quote;
    std::string out = "{\"version\":1,\"dnd\":" + std::string(settings.dnd ? "true" : "false") +
                      ",\"auto_answer\":" + (settings.auto_answer ? "true" : "false") +
                      ",\"always_on_top\":" + (settings.always_on_top ? "true" : "false") +
                      ",\"call_sounds\":" + (settings.call_sounds ? "true" : "false") +
                      ",\"sounds_device\":" + quote(settings.sounds_device) +
                      ",\"auto_record\":" + (settings.auto_record ? "true" : "false") +
                      ",\"recordings_dir\":" + quote(settings.recordings_dir) +
                      ",\"hold_music\":" + (settings.hold_music ? "true" : "false") +
                      ",\"hold_music_file\":" + quote(settings.hold_music_file) +
                      ",\"active_account\":" + quote(settings.active_account) +
                      ",\"mcp_enabled\":" + (settings.mcp_enabled ? "true" : "false") +
                      ",\"mcp_port\":" + std::to_string(settings.mcp_port) +
                      ",\"mcp_require_token\":" + (settings.mcp_require_token ? "true" : "false") +
                      ",\"mcp_token\":" + quote(settings.mcp_token);
    for (const auto &[key, value] : root_.object) {
        if (key == "version" || key == "dnd" || key == "auto_answer" || key == "always_on_top" ||
            key == "call_sounds" || key == "sounds_device" || key == "auto_record" ||
            key == "recordings_dir" || key == "hold_music" || key == "hold_music_file" || key == "active_account" ||
            key == "mcp_enabled" || key == "mcp_port" || key == "mcp_require_token" || key == "mcp_token")
            continue;
        out += "," + quote(key) + ":" + json::serialize(value);
    }
    return out + "}\n";
}

bool SettingsStore::save(std::string &error) {
    if (!writable_) {
        error = "the settings file could not be read at startup; it is not overwritten";
        return false;
    }
    const std::string text = serialize();
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty())
        std::filesystem::create_directories(parent, ec);
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write the settings file";
            return false;
        }
        out << text;
        out.flush();
        if (!out) {
            error = "cannot write the settings file";
            return false;
        }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot replace the settings file (error " + std::to_string(GetLastError()) + ")";
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

} // namespace sosip
