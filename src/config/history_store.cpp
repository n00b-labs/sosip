#include "config/history_store.h"

#include "config/store.h"

#include <fstream>
#include <sstream>

#include <windows.h>

namespace sosip {
namespace {

bool read_file(const std::filesystem::path &path, std::string &out) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return !in.bad();
}

bool parse_entry(const json::Value &item, HistoryEntry &e, std::string &reason) {
    if (item.type != json::Value::Type::Object) {
        reason = "entry is not an object";
        return false;
    }
    std::string kind, result;
    const json::Value *time = item.find("time");
    if (!item.get_string("direction", kind) || !item.get_string("number", e.number) ||
        !item.get_string("result", result) || !time ||
        time->type != json::Value::Type::Number || !time->integer || time->int_value < 0 ||
        !item.get_int("duration", e.duration, 0, 100000000)) {
        reason = "missing or malformed field";
        return false;
    }
    if (!parse_call_kind(kind, e.kind)) {
        reason = "unknown direction \"" + kind + "\"";
        return false;
    }
    if (!parse_call_result(result, e.result)) {
        reason = "unknown result \"" + result + "\"";
        return false;
    }
    e.time = time->int_value;
    item.get_string("name", e.name);
    item.get_string("uri", e.uri);
    item.get_string("error", e.error);
    item.get_string("recording", e.recording);
    return true;
}

} // namespace

std::filesystem::path default_history_path() {
    const auto accounts = default_accounts_path();
    return accounts.empty() ? std::filesystem::path() : accounts.parent_path() / "history.json";
}

std::string HistoryStore::serialize(const std::vector<HistoryEntry> &entries,
                                    const std::vector<json::Value> &preserved) {
    using json::quote;
    std::string out = "{\"version\":1,\"calls\":[";
    bool first = true;
    for (const auto &e : entries) {
        if (!first)
            out += ',';
        first = false;
        out += "\n{\"direction\":" + quote(call_kind_name(e.kind)) +
               ",\"number\":" + quote(e.number) + ",\"name\":" + quote(e.name) +
               ",\"uri\":" + quote(e.uri) + ",\"time\":" + std::to_string(e.time) +
               ",\"duration\":" + std::to_string(e.duration) +
               ",\"result\":" + quote(call_result_name(e.result));
        if (!e.error.empty())
            out += ",\"error\":" + quote(e.error);
        if (!e.recording.empty())
            out += ",\"recording\":" + quote(e.recording);
        out += '}';
    }
    for (const auto &raw : preserved) {
        if (!first)
            out += ',';
        first = false;
        out += "\n" + json::serialize(raw);
    }
    out += "\n]}\n";
    return out;
}

bool HistoryStore::load(std::string &error) {
    entries.clear();
    warnings.clear();
    preserved.clear();
    writable_ = false;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        writable_ = true; // a missing file is an empty history
        return true;
    }
    std::string text;
    if (!read_file(path, text)) {
        error = "cannot read the history file";
        return false;
    }
    json::Value root;
    std::string parse_error;
    if (!json::parse(text, root, parse_error)) {
        error = "history file is corrupt (invalid JSON: " + parse_error + ")";
        return false;
    }
    const json::Value *version = root.find("version");
    const json::Value *list = root.find("calls");
    if (!version || version->type != json::Value::Type::Number || !version->integer ||
        version->int_value != 1 || !list || list->type != json::Value::Type::Array) {
        error = "history file is corrupt (bad schema)";
        return false;
    }
    for (std::size_t i = 0; i < list->array.size(); ++i) {
        HistoryEntry e;
        std::string reason;
        if (parse_entry(list->array[i], e, reason)) {
            e.key = next_key_++;
            entries.push_back(std::move(e));
            continue;
        }
        warnings.push_back("history entry " + std::to_string(i + 1) + " skipped: " + reason);
        preserved.push_back(list->array[i]);
    }
    writable_ = true;
    return true;
}

bool HistoryStore::save(std::string &error) {
    if (!writable_) {
        error = "the history file could not be read at startup; it is not overwritten";
        return false;
    }
    const std::string text = serialize(entries, preserved);
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty())
        std::filesystem::create_directories(parent, ec);
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write the history file";
            return false;
        }
        out << text;
        out.flush();
        if (!out) {
            error = "cannot write the history file";
            return false;
        }
    }
    // One atomic replace, as in AccountStore::save.
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot replace the history file (error " + std::to_string(GetLastError()) + ")";
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

bool HistoryStore::add(HistoryEntry entry, std::string &error) {
    entry.key = next_key_++;
    entries.insert(entries.begin(), std::move(entry));
    const std::size_t room = preserved.size() >= kMaxEntries ? 0 : kMaxEntries - preserved.size();
    // Never drop the entry just added, even when preserved entries fill the cap.
    const std::size_t keep = room > 0 ? room : 1;
    if (entries.size() > keep)
        entries.resize(keep);
    return save(error);
}

bool HistoryStore::remove(std::uint64_t key, std::string &error) {
    const int index = find(key);
    if (index < 0) {
        error = "no such history entry";
        return false;
    }
    HistoryEntry backup = entries[static_cast<std::size_t>(index)];
    entries.erase(entries.begin() + index);
    if (!save(error)) {
        entries.insert(entries.begin() + index, std::move(backup));
        return false;
    }
    return true;
}

bool HistoryStore::drop_recording(std::uint64_t key, std::string &error) {
    const int index = find(key);
    if (index < 0) {
        error = "no such history entry";
        return false;
    }
    std::string backup;
    backup.swap(entries[static_cast<std::size_t>(index)].recording);
    if (!save(error)) {
        backup.swap(entries[static_cast<std::size_t>(index)].recording);
        return false;
    }
    return true;
}

bool HistoryStore::clear(std::string &error) {
    auto old_entries = std::move(entries);
    auto old_preserved = std::move(preserved);
    entries.clear();
    preserved.clear();
    if (!save(error)) {
        entries = std::move(old_entries);
        preserved = std::move(old_preserved);
        return false;
    }
    return true;
}

int HistoryStore::find(std::uint64_t key) const {
    for (std::size_t i = 0; i < entries.size(); ++i)
        if (entries[i].key == key)
            return static_cast<int>(i);
    return -1;
}

} // namespace sosip
