#pragma once

// What Explorer does for the window: folders, players, the Recycle Bin. Each
// job runs on a thread of its own, because a dialog or a slow player must not
// stop the window while a call is up. UI thread only; results are polled.

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <string>

namespace sosip {

enum class ShellJob {
    OpenFolder, // made first when it is missing
    PlayFile,   // a .wav in the program Windows opens it with
    ShowFile,   // its folder, with the file selected
    RecycleFile,
    PickFolder, // for recordings: a dialog that starts in path; the result's path is the choice
    PickMusic,  // a music file; the first time it starts in path, then where the last one was
};

struct ShellResult {
    ShellJob job = ShellJob::OpenFolder;
    std::uint64_t key = 0; // as given to shell_start
    std::filesystem::path path;
    std::string error;     // empty = done
    bool cancelled = false; // a dialog: closed without a choice
};

// False when the thread could not be started.
bool shell_start(ShellJob job, const std::filesystem::path &path, std::uint64_t key, HWND owner);
// The next finished job, if any.
bool shell_take(ShellResult &result);

} // namespace sosip
