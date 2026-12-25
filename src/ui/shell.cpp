#include "ui/shell.h"

#include <cstdio>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace sosip {
namespace {

struct Finished {
    std::mutex mutex;
    std::deque<ShellResult> results;
};

// Never freed: a player may still be starting when the program ends.
Finished &finished() {
    static auto *f = new Finished;
    return *f;
}

std::string code_text(const char *what, unsigned long code) {
    char text[96];
    std::snprintf(text, sizeof(text), "%s failed (0x%08lx)", what, code);
    return text;
}

std::string open(const std::filesystem::path &path, HWND owner) {
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.hwnd = owner;
    info.lpVerb = L"open";
    info.lpFile = path.c_str();
    info.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&info) ? std::string() : code_text("opening it", GetLastError());
}

std::string show(const std::filesystem::path &path) {
    PIDLIST_ABSOLUTE item = nullptr;
    HRESULT hr = SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr);
    if (SUCCEEDED(hr))
        hr = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
    CoTaskMemFree(item);
    return SUCCEEDED(hr) ? std::string() : code_text("showing it", static_cast<unsigned long>(hr));
}

std::string recycle(const std::filesystem::path &path) {
    std::wstring from = path.wstring();
    from.push_back(L'\0'); // a list, ended by an empty name
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    // Some drives have no Recycle Bin: there Windows asks first.
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT | FOF_NOERRORUI;
    const int err = SHFileOperationW(&op);
    if (err)
        return code_text("deleting it", static_cast<unsigned long>(err));
    if (op.fAnyOperationsAborted)
        return "it was not deleted";
    std::error_code ec;
    return std::filesystem::exists(path, ec) ? "the file is still there" : std::string();
}

void pick(ShellResult &result, HWND owner) {
    IFileOpenDialog *dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr)) {
        result.error = code_text("the dialog", static_cast<unsigned long>(hr));
        return;
    }
    const bool folder = result.job == ShellJob::PickFolder;
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST) | FOS_FORCEFILESYSTEM |
                       FOS_PATHMUSTEXIST);
    dialog->SetTitle(folder ? L"Folder for call recordings" : L"Music for held calls");
    if (!folder) {
        const COMDLG_FILTERSPEC types[] = {{L"Music", L"*.mp3;*.wav;*.m4a;*.wma;*.flac;*.aac"}};
        dialog->SetFileTypes(1, types);
        // Windows remembers a dialog's last folder by this number.
        static constexpr GUID kMusicDialog = {0x5b1f6c0e, 0x2d57, 0x4c1b, {0x9a, 0x3e, 0x71, 0xd4, 0x08, 0xb6, 0x52, 0xaf}};
        dialog->SetClientGuid(kMusicDialog);
    }
    IShellItem *start = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(result.path.c_str(), nullptr, IID_PPV_ARGS(&start)))) {
        if (folder)
            dialog->SetFolder(start);
        else
            dialog->SetDefaultFolder(start);
        start->Release();
    }
    hr = dialog->Show(owner);
    IShellItem *chosen = nullptr;
    if (SUCCEEDED(hr))
        hr = dialog->GetResult(&chosen);
    if (SUCCEEDED(hr)) {
        PWSTR name = nullptr;
        hr = chosen->GetDisplayName(SIGDN_FILESYSPATH, &name);
        if (SUCCEEDED(hr))
            result.path = name;
        CoTaskMemFree(name);
        chosen->Release();
    }
    dialog->Release();
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        result.cancelled = true;
    else if (FAILED(hr))
        result.error = code_text("the dialog", static_cast<unsigned long>(hr));
}

void run(ShellResult result, HWND owner) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::error_code ec;
    switch (result.job) {
    case ShellJob::OpenFolder:
        std::filesystem::create_directories(result.path, ec);
        // Only a folder: anything else at this path would be started.
        // The "\\" at the end keeps "name" from meaning "name.exe" beside it.
        result.error = std::filesystem::is_directory(result.path, ec) ? open(result.path / "", owner)
                                                                      : "the folder is not there";
        break;
    case ShellJob::PlayFile:
        // The path comes from history.json: "open" would start a program too.
        result.error = _wcsicmp(result.path.extension().c_str(), L".wav") == 0 ? open(result.path, owner)
                                                                               : "it is not a .wav file";
        break;
    case ShellJob::ShowFile: result.error = show(result.path); break;
    case ShellJob::RecycleFile:
        result.error = _wcsicmp(result.path.extension().c_str(), L".wav") == 0 ? recycle(result.path)
                                                                               : "it is not a .wav file";
        break;
    case ShellJob::PickFolder:
    case ShellJob::PickMusic: pick(result, owner); break;
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    Finished &f = finished();
    std::lock_guard<std::mutex> lock(f.mutex);
    f.results.push_back(std::move(result));
}

} // namespace

bool shell_start(ShellJob job, const std::filesystem::path &path, std::uint64_t key, HWND owner) {
    ShellResult request;
    request.job = job;
    request.key = key;
    request.path = path;
    (void)finished(); // made on this thread
    try {
        std::thread(run, std::move(request), owner).detach();
    } catch (const std::system_error &) {
        return false;
    }
    return true;
}

bool shell_take(ShellResult &result) {
    Finished &f = finished();
    std::lock_guard<std::mutex> lock(f.mutex);
    if (f.results.empty())
        return false;
    result = std::move(f.results.front());
    f.results.pop_front();
    return true;
}

} // namespace sosip
