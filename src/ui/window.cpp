#include "ui/window.h"

#include "ui/bridge.h"
#include "ui/control.h"
#include "ui/tray.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/Log.h>
#include "RmlUi_Platform_Win32.h"
#include "RmlUi_Renderer_DX11.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace {

// Client area in dp (density-independent pixels, 96 dpi = 1.0). The RCSS
// is written in dp, so the window and its content scale together.
constexpr int kClientWidthDp = 400;
constexpr int kClientHeightDp = 640;
// Fixed-size window: the layout is a phone-sized single column.
constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX;
constexpr const wchar_t *kWindowClass = L"sosipWindow";
constexpr const wchar_t *kInstanceMutex = L"Local\\sosip-window-single-instance";
// Longest wait for input between frames; also the refresh rate of the
// call timer. Input and control requests wake the loop at once.
constexpr DWORD kFrameMs = 33;

// Resolves UI asset paths (sosip.rml, style.rcss) against
// <exe_dir>/assets/ui. RmlUi's default FileInterface is a plain fopen()
// relative to the current directory, which breaks when sosip is launched
// from anywhere else.
class UiFileInterface : public Rml::FileInterface {
public:
    explicit UiFileInterface(std::string root) : root_(std::move(root)) {}

    Rml::FileHandle Open(const Rml::String &path) override {
        // Absolute paths (fonts) go through untouched; relative paths are
        // resolved against the asset root.
        const bool absolute = path.size() >= 2 && path[1] == ':';
        const std::string full = absolute ? path : root_ + "\\" + path;
        return reinterpret_cast<Rml::FileHandle>(std::fopen(full.c_str(), "rb"));
    }
    void Close(Rml::FileHandle file) override {
        std::fclose(reinterpret_cast<std::FILE *>(file));
    }
    std::size_t Read(void *buffer, std::size_t size, Rml::FileHandle file) override {
        return std::fread(buffer, 1, size, reinterpret_cast<std::FILE *>(file));
    }
    bool Seek(Rml::FileHandle file, long offset, int origin) override {
        return std::fseek(reinterpret_cast<std::FILE *>(file), offset, origin) == 0;
    }
    std::size_t Tell(Rml::FileHandle file) override {
        return static_cast<std::size_t>(
            std::ftell(reinterpret_cast<std::FILE *>(file)));
    }

private:
    std::string root_;
};

// Routes RmlUi warnings and errors (missing fonts, bad CSS, ...) to stderr
// so a blank or text-less UI is diagnosable instead of silent.
class LoggingSystemInterface : public SystemInterface_Win32 {
public:
    bool LogMessage(Rml::Log::Type type, const Rml::String &message) override {
        if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT ||
            type == Rml::Log::LT_WARNING)
            std::fprintf(stderr, "rmlui: %s\n", message.c_str());
        return true;
    }
};

std::string exe_dir() {
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    std::wstring path(buffer, length);
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos)
        return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, path.data(), static_cast<int>(slash),
                                           nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, path.data(), static_cast<int>(slash),
                        result.data(), needed, nullptr, nullptr);
    return result;
}

// The theme's own faces, next to the stylesheet; "Play" and "Russo One"
// cover Latin and Cyrillic, the Windows fonts below fill in the rest.
// RmlUi reads the family name (and weight/style) from the font file
// itself: "Segoe UI" (regular, semibold, bold), "Arial" (regular, bold)
// and "Consolas" (regular, bold) for monospace labels.
bool load_fonts() {
    bool any = false;
    for (const char *name : {"fonts/Play-Regular.ttf", "fonts/Play-Bold.ttf", "fonts/RussoOne-Regular.ttf"}) {
        const bool ok = Rml::LoadFontFace(name);
        if (!ok)
            std::fprintf(stderr, "sosip: font %s failed to load\n", name);
        any |= ok;
    }
    char windows[MAX_PATH] = {};
    const UINT length = GetSystemWindowsDirectoryA(windows, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return false;
    const std::string dir = std::string(windows, length) + "\\Fonts\\";
    const auto load = [&](const char *name, bool fallback) {
        const std::string path = dir + name;
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            return;
        const bool ok = Rml::LoadFontFace(path, fallback);
        if (!ok)
            std::fprintf(stderr, "sosip: font %s failed to load\n", path.c_str());
        any |= ok;
    };
    load("segoeui.ttf", true);
    load("seguisb.ttf", false);
    load("segoeuib.ttf", true);
    load("arial.ttf", true);
    load("arialbd.ttf", true);
    load("consola.ttf", false);
    load("consolab.ttf", false);
    return any;
}

struct Dx11 {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    IDXGISwapChain *swap_chain = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    int width = 0;
    int height = 0;
};

bool dx11_init(HWND hwnd, Dx11 &dx) {
    RECT rect{};
    GetClientRect(hwnd, &rect);
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Width = rect.right - rect.left;
    desc.BufferDesc.Height = rect.bottom - rect.top;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferDesc.RefreshRate.Numerator = 60;
    desc.BufferDesc.RefreshRate.Denominator = 1;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = hwnd;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL feature{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, const_cast<D3D_FEATURE_LEVEL *>(levels),
        2, D3D11_SDK_VERSION, &desc, &dx.swap_chain, &dx.device, &feature, &dx.context);
    if (FAILED(hr)) {
        std::fprintf(stderr, "error: D3D11CreateDeviceAndSwapChain failed: 0x%08lx\n",
                     static_cast<unsigned long>(hr));
        return false;
    }
    dx.width = desc.BufferDesc.Width;
    dx.height = desc.BufferDesc.Height;
    return true;
}

void dx11_create_rtv(Dx11 &dx) {
    ID3D11Texture2D *back_buffer = nullptr;
    if (FAILED(dx.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))) || !back_buffer)
        return;
    if (FAILED(dx.device->CreateRenderTargetView(back_buffer, nullptr, &dx.rtv)))
        dx.rtv = nullptr;
    back_buffer->Release();
}

void dx11_cleanup(Dx11 &dx) {
    if (dx.rtv)
        dx.rtv->Release();
    if (dx.swap_chain)
        dx.swap_chain->Release();
    if (dx.context)
        dx.context->Release();
    if (dx.device)
        dx.device->Release();
    dx = Dx11{};
}

// Outer window size for a client area of the given dp size at dpi.
SIZE window_size_for_dpi(UINT dpi) {
    RECT rect = {0, 0, MulDiv(kClientWidthDp, static_cast<int>(dpi), 96),
                 MulDiv(kClientHeightDp, static_cast<int>(dpi), 96)};
    AdjustWindowRectExForDpi(&rect, kWindowStyle, FALSE, 0, dpi);
    return {rect.right - rect.left, rect.bottom - rect.top};
}

// SOSIP_UI_SCALE (e.g. "1.0", "1.5"): a fixed UI scale instead of the
// monitor's DPI, for checking the layout at other scales on one display.
// 0 when unset or not a number in 0.5..4.
float scale_override() {
    char buf[16] = {};
    if (GetEnvironmentVariableA("SOSIP_UI_SCALE", buf, sizeof(buf)) == 0)
        return 0.f;
    const float v = static_cast<float>(std::atof(buf));
    return v >= 0.5f && v <= 4.f ? v : 0.f;
}

// Shared with run_window, which registers it as the text input handler.
TextInputMethodEditor_Win32 g_text_input_method_editor;

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    UiState *ui = reinterpret_cast<UiState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_DPICHANGED && ui && scale_override() == 0.f) {
        // Move to the suggested rect; the frame loop resizes the swap chain.
        const RECT *suggested = reinterpret_cast<const RECT *>(lparam);
        if (ui->context)
            ui->context->SetDensityIndependentPixelRatio(static_cast<float>(HIWORD(wparam)) / 96.f);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    if (ui && tray_message(*ui, hwnd, msg, wparam, lparam))
        return 0;
    if (ui && ui->context) {
        // false = the context consumed the input message.
        if (!RmlWin32::WindowProcedure(ui->context, g_text_input_method_editor, hwnd, msg, wparam,
                                       lparam))
            return 0;
    }
    if (msg == WM_APP_ENGINE_EVENT) {
        auto *message = reinterpret_cast<sosip::EngineEventMessage *>(lparam);
        if (ui)
            bridge_handle_engine_event(*ui, message);
        else
            delete message;
        return 0;
    }
    if (msg == WM_DESTROY) {
        tray_remove(hwnd);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// A second window would register the same account twice and fight for
// control.json: bring the running one forward instead.
// SOSIP_INSTANCE names a copy that may run beside it: tests with a profile of
// their own.
HANDLE claim_single_instance() {
    std::wstring name = kInstanceMutex;
    wchar_t instance[64] = {};
    const DWORD length = GetEnvironmentVariableW(L"SOSIP_INSTANCE", instance, 64);
    if (length > 0 && length < 64)
        name += L"-" + std::wstring(instance);
    HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str());
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        if (HWND other = FindWindowW(kWindowClass, nullptr))
            show_window(other); // also out of the tray
        std::fprintf(stderr, "sosip: another sosip window is already running\n");
        return nullptr;
    }
    return mutex ? mutex : INVALID_HANDLE_VALUE;
}

// Everything run_window may have set up, released in reverse order on
// every exit path.
struct WindowResources {
    HANDLE instance_mutex = nullptr;
    HINSTANCE instance = nullptr;
    bool class_registered = false;
    HWND hwnd = nullptr;
    Dx11 dx;
    bool rml_initialised = false;
    bool control_started = false;

    void release(UiState &ui) {
        bridge_mcp_shutdown(ui); // its requests wait on the control queue: first
        if (control_started)
            control_stop(ui);
        control_started = false;
        ui.engine.stop(); // the engine posts to hwnd: stop it while hwnd is alive
        if (hwnd)
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0); // no UiState access from here on
        bridge_cleanup(ui);
        if (rml_initialised)
            Rml::Shutdown();
        rml_initialised = false;
        dx11_cleanup(dx);
        if (hwnd && IsWindow(hwnd))
            DestroyWindow(hwnd);
        hwnd = nullptr;
        if (class_registered)
            UnregisterClassW(kWindowClass, instance);
        class_registered = false;
        if (instance_mutex && instance_mutex != INVALID_HANDLE_VALUE)
            CloseHandle(instance_mutex);
        instance_mutex = nullptr;
    }
};

} // namespace

int run_window() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WindowResources res;
    res.instance_mutex = claim_single_instance();
    if (!res.instance_mutex)
        return 0; // the running window was brought forward

    UiState ui;
    std::string store_error;
    const bool store_ok = ui.store.load(store_error);
    std::string history_error;
    const bool history_ok = ui.history.load(history_error);
    std::string contacts_error;
    const bool contacts_ok = ui.contacts.load(contacts_error);
    std::string settings_error;
    const bool settings_ok = ui.settings.load(settings_error);

    res.instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = res.instance;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(IDC_ARROW));
    wc.hIcon = LoadIconW(res.instance, L"IDI_APPICON"); // src/sosip.rc
    wc.hIconSm = static_cast<HICON>(LoadImageW(res.instance, L"IDI_APPICON", IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON),
                                               GetSystemMetrics(SM_CYSMICON), 0));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc)) {
        std::fprintf(stderr, "error: RegisterClassExW failed\n");
        res.release(ui);
        return 1;
    }
    res.class_registered = true;

    const SIZE initial = window_size_for_dpi(GetDpiForSystem());
    res.hwnd = CreateWindowExW(0, kWindowClass, L"sosip", kWindowStyle, CW_USEDEFAULT,
                               CW_USEDEFAULT, initial.cx, initial.cy, nullptr, nullptr,
                               res.instance, nullptr);
    if (!res.hwnd) {
        std::fprintf(stderr, "error: CreateWindowExW failed\n");
        res.release(ui);
        return 1;
    }
    HWND hwnd = res.hwnd;
    // The window may have opened on a monitor with another DPI.
    const float forced = scale_override();
    const UINT dpi = forced > 0.f ? static_cast<UINT>(96.f * forced + 0.5f) : GetDpiForWindow(hwnd);
    const SIZE size = window_size_for_dpi(dpi);
    SetWindowPos(hwnd, nullptr, 0, 0, size.cx, size.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    ui.hwnd = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&ui));

    if (!dx11_init(hwnd, res.dx)) {
        res.release(ui);
        return 1;
    }
    Dx11 &dx = res.dx;
    dx11_create_rtv(dx);

    LoggingSystemInterface system_interface;
    system_interface.SetWindow(hwnd);
    RenderInterface_DX11 renderer(dx.device);
    // The DX11 renderer starts with a 0x0 viewport and draws nothing until
    // SetViewport is called (the Win32_DX11 sample calls it on WM_SIZE).
    renderer.SetViewport(dx.width, dx.height);
    Rml::SetSystemInterface(&system_interface);
    Rml::SetRenderInterface(&renderer);
    const std::string assets_root = exe_dir() + "\\assets\\ui";
    UiFileInterface file_interface(assets_root);
    Rml::SetFileInterface(&file_interface);
    Rml::Initialise();
    res.rml_initialised = true;
    Rml::SetTextInputHandler(&g_text_input_method_editor);
    if (!load_fonts()) {
        std::fprintf(stderr, "error: no font could be loaded\n");
        res.release(ui);
        return 1;
    }
    ui.context = Rml::CreateContext("main", Rml::Vector2i(dx.width, dx.height));
    if (!ui.context) {
        std::fprintf(stderr, "error: Rml::CreateContext failed\n");
        res.release(ui);
        return 1;
    }
    ui.context->SetDensityIndependentPixelRatio(static_cast<float>(dpi) / 96.f);
    ui.document_path = assets_root + "\\sosip.rml";
    if (!bridge_init(ui)) {
        res.release(ui);
        return 1;
    }
    bridge_report_store_load(ui, store_ok, store_error);
    bridge_report_settings_load(ui, settings_ok, settings_error);
    bridge_report_contacts_load(ui, contacts_ok, contacts_error);
    bridge_report_history_load(ui, history_ok, history_error);

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    if (!ui.engine.start(hwnd)) {
        std::fprintf(stderr, "error: engine failed to start\n");
        res.release(ui);
        return 1;
    }
    // Queued by the engine until it is ready.
    if (ui.selected_account < 0)
        bridge_select_startup_account(ui);
    res.control_started = control_start(ui, hwnd);
    bridge_mcp_start(ui);
    tray_add(hwnd);
    if (ui.settings.settings.always_on_top)
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    MSG msg{};
    bool running = true;
    while (running) {
        // Sleep until input, a posted message (engine event, control
        // request wake-up) or the next frame tick.
        MsgWaitForMultipleObjectsEx(0, nullptr, kFrameMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running)
            break;

        control_process(ui);
        bridge_mcp_tick(ui);
        bridge_shell_tick(ui);
        tray_tick(ui, hwnd);

        // Hidden in the tray: calls and commands go on, nothing is drawn.
        if (!IsWindowVisible(hwnd)) {
            control_fail_pending_capture("the window is hidden in the tray");
            continue;
        }
        // Minimised: nothing to draw, and a 0x0 swap chain must not be made.
        RECT rect{};
        GetClientRect(hwnd, &rect);
        const int w = rect.right - rect.left;
        const int h = rect.bottom - rect.top;
        if (IsIconic(hwnd) || w <= 0 || h <= 0) {
            control_fail_pending_capture("the window is minimised");
            continue;
        }
        // Recreate the render target when the client size changes.
        if (w != dx.width || h != dx.height || !dx.rtv) {
            dx.context->ClearState();
            if (dx.rtv)
                dx.rtv->Release();
            dx.rtv = nullptr;
            const HRESULT hr = dx.swap_chain->ResizeBuffers(0, static_cast<UINT>(w),
                                                            static_cast<UINT>(h),
                                                            DXGI_FORMAT_UNKNOWN, 0);
            if (SUCCEEDED(hr))
                dx11_create_rtv(dx);
            else
                std::fprintf(stderr, "sosip: ResizeBuffers failed: 0x%08lx\n",
                             static_cast<unsigned long>(hr));
            dx.width = w;
            dx.height = h;
            ui.context->SetDimensions(Rml::Vector2i(w, h));
            renderer.SetViewport(w, h);
        }
        if (!dx.rtv) {
            control_fail_pending_capture("no render target");
            continue;
        }

        bridge_refresh(ui);
        if (ui.context->Update()) {
            renderer.Clear(dx.rtv);
            renderer.BeginFrame();
            ui.context->Render();
            renderer.EndFrame(dx.rtv);
            control_capture_pending(dx.device, dx.context, dx.swap_chain);
            const HRESULT hr = dx.swap_chain->Present(1, 0);
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
                std::fprintf(stderr, "sosip: the graphics device was lost (0x%08lx)\n",
                             static_cast<unsigned long>(hr));
                bridge_log(ui, "Graphics device lost: restart sosip");
                running = false;
            }
        }
    }

    res.release(ui);
    return 0;
}
