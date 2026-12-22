#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string_view>

namespace sosip {

// A text log that never takes more than about twice max_bytes on disk:
// once the file passes the limit it becomes "<name>.1" (replacing the
// previous one) and a new file is started, also while the program runs.
class RotatingLog {
public:
    RotatingLog() = default;
    ~RotatingLog() { close(); }
    RotatingLog(const RotatingLog &) = delete;
    RotatingLog &operator=(const RotatingLog &) = delete;

    bool open(const std::filesystem::path &path, std::uintmax_t max_bytes);
    // One line, flushed at once; a newline is added.
    void write(std::string_view line);
    void close();

private:
    bool reopen();

    std::FILE *file_ = nullptr;
    std::filesystem::path path_;
    std::uintmax_t max_bytes_ = 0;
    std::uintmax_t size_ = 0;
};

} // namespace sosip
