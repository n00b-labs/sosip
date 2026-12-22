#include "support/rotating_log.h"

#include <system_error>

namespace sosip {

bool RotatingLog::open(const std::filesystem::path &path, std::uintmax_t max_bytes) {
    close();
    path_ = path;
    max_bytes_ = max_bytes;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    return reopen();
}

bool RotatingLog::reopen() {
    std::error_code ec;
    size_ = std::filesystem::file_size(path_, ec);
    if (ec)
        size_ = 0;
    const wchar_t *mode = L"ab";
    if (size_ > max_bytes_) {
        std::filesystem::path old = path_;
        old += L".1";
        std::filesystem::rename(path_, old, ec); // replaces an older one
        if (ec)
            mode = L"wb"; // still bounded when the old file cannot be replaced
        size_ = 0;
    }
    file_ = _wfopen(path_.c_str(), mode);
    return file_ != nullptr;
}

void RotatingLog::write(std::string_view line) {
    if (!file_)
        return;
    std::fwrite(line.data(), 1, line.size(), file_);
    std::fputc('\n', file_);
    std::fflush(file_);
    size_ += line.size() + 1;
    if (size_ > max_bytes_) {
        close();
        (void)reopen();
    }
}

void RotatingLog::close() {
    if (file_)
        std::fclose(file_);
    file_ = nullptr;
}

} // namespace sosip
