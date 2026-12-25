#pragma once

// Reads a music file (MP3, WAV, M4A, WMA, FLAC: what Windows can decode) for
// a held call, on a thread of its own: a long file takes a moment.

#include "core/hold_music.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace sosip {

// The file types offered in the dialog.
bool is_music_file(const std::filesystem::path &path);

struct LoadedMusic {
    std::uint64_t key = 0; // as given to music_load
    std::filesystem::path source; // as given to music_load
    std::filesystem::path path;   // the copy, else the source
    HoldMusic music;       // null when it could not be read
    std::string error;
    std::string copy_error; // read, but not copied
};

// copy_to: once the file is read, it is copied into this folder, so that the
// user can move or delete it; empty, or already there: no copy. A key older
// than the newest one is not copied. False when no thread could be started.
bool music_load(const std::filesystem::path &path, std::uint64_t key, const std::filesystem::path &copy_to = {});
// The next finished file, if any.
bool music_take(LoadedMusic &loaded);

} // namespace sosip
