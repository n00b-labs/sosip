#pragma once

#include "core/history.h"
#include "support/json.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace sosip {

// %APPDATA%\sosip\history.json (empty path if APPDATA is unset).
std::filesystem::path default_history_path();

// The call history file: {"version":1,"calls":[...]}, newest call first.
//
// load() fails only when the file as a whole is unusable (unreadable,
// invalid JSON, wrong schema); the file is then left alone and save()
// refuses to overwrite it until a load succeeds. A single bad entry is
// skipped with a line in `warnings` and kept verbatim in `preserved`,
// which save() writes back after the readable entries.
//
// At most kMaxEntries calls are kept: add() drops the oldest readable
// entries beyond that (preserved entries are never dropped by it).
// save() writes a temp file and atomically replaces the target.
class HistoryStore {
public:
    static constexpr std::size_t kMaxEntries = 500;

    std::vector<HistoryEntry> entries;  // newest first
    std::vector<std::string> warnings;  // one per skipped entry, from the last load
    std::vector<json::Value> preserved; // skipped entries, written back as they were
    std::filesystem::path path;

    explicit HistoryStore(std::filesystem::path p = {}) : path(std::move(p)) {
        if (path.empty())
            path = default_history_path();
    }

    bool load(std::string &error);
    bool save(std::string &error);
    // add() puts the entry first, applies the cap and saves. The entry stays
    // in memory even when the save fails (the call did happen).
    bool add(HistoryEntry entry, std::string &error);
    // remove() and clear() save; on a failed save the list is restored.
    bool remove(std::uint64_t key, std::string &error);
    // Forget the entry's recording (the file itself is not touched) and save.
    bool drop_recording(std::uint64_t key, std::string &error);
    // Removes every entry, unreadable ones too.
    bool clear(std::string &error);
    // Index of the entry with this key, or -1.
    int find(std::uint64_t key) const;

    static std::string serialize(const std::vector<HistoryEntry> &entries,
                                 const std::vector<json::Value> &preserved);

private:
    std::uint64_t next_key_ = 1;
    bool writable_ = true; // false after a load that could not read the file
};

} // namespace sosip
