#include "ui/main_window.h"

#include "config/store.h"
#include "core/call_state.h"
#include "sip/engine.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <d3d11.h>
#include <dxgi.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

// Forward declaration required by ImGui 1.93.1 (kept in a #if 0 block in
// imgui_impl_win32.h to avoid dragging in <windows.h>).
LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg,
                                       WPARAM wParam, LPARAM lParam);

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace {

struct UiState {
    sosip::SipEngine engine;
    sosip::CallStateMachine call;
    sosip::AccountStore store;
    std::vector<sosip::WasapiDevice> sources;
    std::vector<sosip::WasapiDevice> players;
    int selected_account = -1;
    int selected_source = 0; // 0 = Default
    int selected_player = 0;
    char number[128] = {};
    bool registered = false;
    bool registering = false;
    std::string status_text = "Engine starting...";
    // Add-account form. The password lives only in this buffer (and in
    // Account::password during add) until AccountStore::save DPAPI-protects
    // it; it is never logged or printed.
    char form_display_name[128] = {};
    char form_login[128] = {};
    char form_server[256] = {};
    char form_auth_user[128] = {};
    char form_password[256] = {};
    int form_port = 5060;
    int form_transport = 0; // 0 = udp, 1 = tcp
    int form_regint = 3600;
    std::string form_error;
    std::chrono::steady_clock::time_point connected_at{};
    HWND hwnd = nullptr;
};

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam))
        return true;
    UiState *ui = reinterpret_cast<UiState *>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_APP_ENGINE_EVENT && ui) {
        auto *message = reinterpret_cast<sosip::EngineEventMessage *>(lparam);
        if (message) {
            const sosip::EngineEvent &e = message->event;
            switch (e.type) {
            case sosip::EngineEventType::EngineReady:
                ui->status_text = "Engine ready";
                break;
            case sosip::EngineEventType::EngineError:
                ui->status_text = "Error: " + e.text;
                break;
            case sosip::EngineEventType::RegistrationChanged:
                ui->registered = e.registered;
                ui->registering = e.registering;
                if (!e.registered && !e.registering && !e.text.empty())
                    ui->status_text = "Registration failed: " + e.text;
                break;
            case sosip::EngineEventType::IncomingCall:
                ui->call.on_incoming(e.peer_uri, e.peer_name);
                break;
            case sosip::EngineEventType::OutgoingCall:
                ui->call.on_outgoing(e.peer_uri, e.peer_name);
                break;
            case sosip::EngineEventType::Ringing:
                ui->call.on_ringing();
                break;
            case sosip::EngineEventType::Connected:
                ui->call.on_connected(e.peer_uri, e.peer_name);
                ui->connected_at = std::chrono::steady_clock::now();
                break;
            case sosip::EngineEventType::CallClosed:
                ui->call.on_closed(e.text);
                break;
            case sosip::EngineEventType::CallFailed:
                ui->call.on_failed(e.text.empty() ? "call failed" : e.text);
                break;
            case sosip::EngineEventType::DeviceList:
                ui->sources.clear();
                ui->players.clear();
                for (auto &d : e.devices)
                    (d.kind == sosip::DeviceKind::Source ? ui->sources : ui->players)
                        .push_back(std::move(d));
                break;
            }
            delete message;
        }
        return 0;
    }
    if (msg == WM_SIZE && ui) {
        if (ui->hwnd) {
            // DX11 resize is handled in the render loop via cached size;
            // ImGui reads client size from the window each frame.
        }
    }
    if (msg == WM_DESTROY) {
        if (ui)
            ui->engine.stop();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

void send(UiState &ui, sosip::EngineCommand command) {
    ui.engine.send(std::move(command));
}

sosip::EngineCommand make_command(sosip::EngineCommandType type) {
    sosip::EngineCommand c;
    c.type = type;
    return c;
}

std::string device_label(const sosip::WasapiDevice &d) {
    return d.friendly_name.empty() ? d.id : d.friendly_name;
}

int device_index(const std::vector<sosip::WasapiDevice> &devices, const std::string &id) {
    if (id.empty())
        return 0;
    for (std::size_t i = 0; i < devices.size(); ++i)
        if (devices[i].id == id)
            return static_cast<int>(i) + 1;
    return 0;
}

// Returns true when the selection changed; writes the chosen device ID
// (empty = Default) to out_id.
bool device_combo(UiState &ui, const char *label,
                  const std::vector<sosip::WasapiDevice> &devices, int &selected,
                  std::string &out_id) {
    std::vector<std::string> labels;
    labels.emplace_back("Default");
    for (const auto &d : devices)
        labels.push_back(device_label(d));
    std::vector<const char *> items;
    for (const auto &l : labels)
        items.push_back(l.c_str());
    int before = selected;
    bool changed = ImGui::Combo(label, &selected, items.data(),
                                static_cast<int>(items.size()));
    if (selected < 0)
        selected = 0;
    if (selected > static_cast<int>(items.size()) - 1)
        selected = static_cast<int>(items.size()) - 1;
    out_id = (selected == 0) ? std::string{} : devices[static_cast<std::size_t>(selected - 1)].id;
    return changed || selected != before;
}

void persist_device(UiState &ui, sosip::DeviceKind kind, const std::string &id) {
    if (ui.selected_account < 0 ||
        static_cast<std::size_t>(ui.selected_account) >= ui.store.accounts.size())
        return;
    auto &account = ui.store.accounts[static_cast<std::size_t>(ui.selected_account)];
    if (kind == sosip::DeviceKind::Source)
        account.audio_source_dev = id;
    else
        account.audio_player_dev = id;
    std::string error;
    if (!ui.store.save(error))
        ui.status_text = "Failed to save device choice: " + error;
}

bool call_active(const UiState &ui) {
    const auto state = ui.call.state();
    return state == sosip::CallState::IncomingRinging ||
           state == sosip::CallState::OutgoingRinging ||
           state == sosip::CallState::Connected ||
           state == sosip::CallState::Ending;
}

// Select the account at index in ui.store, sync the device combos and
// ask the engine to load it. Used by the Account combo, by run_window's
// initial selection, and by the add/remove form.
void select_account_index(UiState &ui, int index) {
    if (index < 0 ||
        static_cast<std::size_t>(index) >= ui.store.accounts.size())
        return;
    ui.selected_account = index;
    const auto &a = ui.store.accounts[static_cast<std::size_t>(index)];
    ui.selected_source = device_index(ui.sources, a.audio_source_dev);
    ui.selected_player = device_index(ui.players, a.audio_player_dev);
    auto command = make_command(sosip::EngineCommandType::SelectAccount);
    command.text = a.id;
    send(ui, std::move(command));
    ui.registered = false;
    ui.registering = true;
}

void clear_account_form(UiState &ui) {
    std::memset(ui.form_display_name, 0, sizeof(ui.form_display_name));
    std::memset(ui.form_login, 0, sizeof(ui.form_login));
    std::memset(ui.form_server, 0, sizeof(ui.form_server));
    std::memset(ui.form_auth_user, 0, sizeof(ui.form_auth_user));
    // Overwrite the password buffer before clearing so the secret is not
    // left in the array between frames.
    volatile char *pw = reinterpret_cast<volatile char *>(ui.form_password);
    for (std::size_t i = 0; i < sizeof(ui.form_password); ++i)
        pw[i] = 0;
    ui.form_port = 5060;
    ui.form_transport = 0;
    ui.form_regint = 3600;
    ui.form_error.clear();
}

void add_account_from_form(UiState &ui) {
    ui.form_error.clear();
    sosip::Account account;
    account.id = sosip::generate_account_id();
    account.display_name = ui.form_display_name;
    account.login = ui.form_login;
    account.server = ui.form_server;
    account.port = ui.form_port;
    account.transport = ui.form_transport == 1 ? "tcp" : "udp";
    account.auth_user = ui.form_auth_user;
    account.password = ui.form_password; // in memory only, below
    account.regint = ui.form_regint;

    std::string error;
    if (!sosip::validate_account(account, error)) {
        ui.form_error = error;
        return;
    }
    if (!ui.store.load(error)) {
        ui.form_error = "Failed to load accounts: " + error;
        return;
    }
    if (!ui.store.add(account, error)) {
        ui.form_error = error;
        return;
    }
    if (!ui.store.save(error)) {
        ui.form_error = "Failed to save accounts: " + error;
        // Revert the in-memory list to what is actually persisted.
        std::string reload_error;
        (void)ui.store.load(reload_error);
        return;
    }
    const std::string new_id = account.id;
    clear_account_form(ui);
    for (std::size_t i = 0; i < ui.store.accounts.size(); ++i) {
        if (ui.store.accounts[i].id == new_id) {
            select_account_index(ui, static_cast<int>(i));
            break;
        }
    }
}

void remove_selected_account(UiState &ui) {
    if (ui.selected_account < 0 ||
        static_cast<std::size_t>(ui.selected_account) >= ui.store.accounts.size() ||
        call_active(ui))
        return;
    const std::string id = ui.store.accounts[static_cast<std::size_t>(ui.selected_account)].id;
    std::string error;
    if (!ui.store.load(error)) {
        ui.form_error = "Failed to load accounts: " + error;
        return;
    }
    if (!ui.store.remove(id, error)) {
        ui.form_error = error;
        return;
    }
    if (!ui.store.save(error)) {
        ui.form_error = "Failed to save accounts: " + error;
        std::string reload_error;
        (void)ui.store.load(reload_error);
        return;
    }
    ui.selected_account = -1;
    ui.selected_source = 0;
    ui.selected_player = 0;
    ui.registered = false;
    ui.registering = false;
    // Tell the engine to drop the current UA (empty id = deselect).
    auto command = make_command(sosip::EngineCommandType::SelectAccount);
    command.text.clear();
    send(ui, std::move(command));
    ui.form_error.clear();
}

void draw_account_settings(UiState &ui) {
    ImGui::Separator();
    ImGui::Text("Account settings");

    bool has_selection = ui.selected_account >= 0 &&
        static_cast<std::size_t>(ui.selected_account) < ui.store.accounts.size();
    ImGui::BeginDisabled(!has_selection || call_active(ui));
    if (ImGui::Button("Remove selected account")) {
        remove_selected_account(ui);
    }
    ImGui::EndDisabled();

    ImGui::InputText("Display name", ui.form_display_name,
                     sizeof(ui.form_display_name));
    ImGui::InputText("Login", ui.form_login, sizeof(ui.form_login));
    ImGui::InputText("Server", ui.form_server, sizeof(ui.form_server));
    ImGui::InputInt("Port", &ui.form_port);
    const char *transports[] = {"udp", "tcp"};
    ImGui::Combo("Transport", &ui.form_transport, transports,
                 static_cast<int>(std::size(transports)));
    ImGui::InputText("Auth user (empty = login)", ui.form_auth_user,
                     sizeof(ui.form_auth_user));
    ImGui::InputInt("Regint (seconds)", &ui.form_regint);
    ImGui::InputText("Password", ui.form_password, sizeof(ui.form_password),
                     ImGuiInputTextFlags_Password);
    if (ImGui::Button("Add account"))
        add_account_from_form(ui);
    if (!ui.form_error.empty())
        ImGui::TextColored(ImVec4(0.95f, 0.4f, 0.35f, 1.0f), "%s",
                           ui.form_error.c_str());
}

void start_call(UiState &ui) {
    std::string number = ui.number;
    if (number.empty())
        return;
    std::string uri;
    if (number.rfind("sip:", 0) == 0 || number.find('@') != std::string::npos) {
        uri = number.rfind("sip:", 0) == 0 ? number : "sip:" + number;
    } else if (ui.selected_account >= 0 &&
               static_cast<std::size_t>(ui.selected_account) < ui.store.accounts.size()) {
        const auto &a = ui.store.accounts[static_cast<std::size_t>(ui.selected_account)];
        uri = "sip:" + number + "@" + a.server + ":" + std::to_string(a.port);
    } else {
        uri = "sip:" + number + "@127.0.0.1:5060";
    }
    auto command = make_command(sosip::EngineCommandType::Call);
    command.text = uri;
    send(ui, std::move(command));
    ui.call.on_outgoing(uri, "");
    ui.number[0] = '\0';
}

void draw_ui(UiState &ui) {
    ImGui::Begin("sosip", nullptr, ImGuiWindowFlags_AlwaysAutoResize);

    // Registration status.
    const auto &state = ui.call.state();
    ImVec4 reg_color(0.6f, 0.6f, 0.6f, 1.0f);
    std::string reg_text = "No account selected";
    if (ui.selected_account >= 0) {
        if (ui.registered) {
            reg_color = ImVec4(0.4f, 0.9f, 0.4f, 1.0f);
            reg_text = "Registered";
        } else if (ui.registering) {
            reg_color = ImVec4(1.0f, 0.85f, 0.3f, 1.0f);
            reg_text = "Registering...";
        } else {
            reg_color = ImVec4(0.95f, 0.4f, 0.35f, 1.0f);
            reg_text = "Not registered";
        }
    }
    ImGui::TextColored(reg_color, "%s", reg_text.c_str());

    // Account combo.
    if (!ui.store.accounts.empty()) {
        std::vector<std::string> labels;
        for (const auto &a : ui.store.accounts) {
            labels.push_back(a.display_name.empty()
                                 ? a.login + "@" + a.server
                                 : a.display_name + " (" + a.login + "@" + a.server + ")");
        }
        std::vector<const char *> items;
        for (const auto &l : labels)
            items.push_back(l.c_str());
        if (ImGui::Combo("Account", &ui.selected_account, items.data(),
                         static_cast<int>(items.size())))
            select_account_index(ui, ui.selected_account);
        if (ui.selected_account >= static_cast<int>(items.size()))
            ui.selected_account = static_cast<int>(items.size()) - 1;
    } else {
        ImGui::TextDisabled("No accounts configured");
        if (ui.selected_account != -1)
            ui.selected_account = -1;
    }

    draw_account_settings(ui);

    // Device combos.
    {
        std::string id;
        if (device_combo(ui, "Microphone", ui.sources, ui.selected_source, id)) {
            persist_device(ui, sosip::DeviceKind::Source, id);
            auto command = make_command(sosip::EngineCommandType::SetDevice);
            command.kind = sosip::DeviceKind::Source;
            command.device_id = id;
            send(ui, std::move(command));
        }
    }
    {
        std::string id;
        if (device_combo(ui, "Speaker", ui.players, ui.selected_player, id)) {
            persist_device(ui, sosip::DeviceKind::Player, id);
            auto command = make_command(sosip::EngineCommandType::SetDevice);
            command.kind = sosip::DeviceKind::Player;
            command.device_id = id;
            send(ui, std::move(command));
        }
    }

    // Number entry.
    bool enter = ImGui::InputText("Number", ui.number, sizeof(ui.number),
                                  ImGuiInputTextFlags_EnterReturnsTrue);
    if (enter && ui.call.can_call(true))
        start_call(ui);

    // Status line + duration.
    std::string status;
    switch (state) {
    case sosip::CallState::Idle: status = "Idle"; break;
    case sosip::CallState::IncomingRinging:
        status = "Incoming call from " +
                 (ui.call.peer_name().empty() ? ui.call.peer_uri() : ui.call.peer_name());
        break;
    case sosip::CallState::OutgoingRinging:
        status = "Calling " + ui.call.peer_uri() + "...";
        break;
    case sosip::CallState::Connected: {
        auto secs = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::steady_clock::now() - ui.connected_at)
                        .count();
        status = "Connected to " + ui.call.peer_uri() +
                 " (" + std::to_string(secs / 60) + ":" +
                 (secs % 60 < 10 ? "0" : "") + std::to_string(secs % 60) + ")";
        break;
    }
    case sosip::CallState::Ending: status = "Ending call..."; break;
    case sosip::CallState::Failed: status = "Failed: " + ui.call.error(); break;
    }
    ImGui::Text("%s", status.c_str());
    if (!ui.status_text.empty())
        ImGui::TextDisabled("%s", ui.status_text.c_str());

    // Dialpad.
    const char *keys[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "*", "0", "#"};
    for (int i = 0; i < 12; ++i) {
        if (ImGui::Button(keys[i], ImVec2(48, 36))) {
            std::size_t len = std::strlen(ui.number);
            if (len + 1 < sizeof(ui.number)) {
                ui.number[len] = keys[i][0];
                ui.number[len + 1] = '\0';
            }
            if (ui.call.can_dtmf()) {
                auto command = make_command(sosip::EngineCommandType::Dtmf);
                command.digit = keys[i][0];
                send(ui, std::move(command));
            }
        }
        if ((i % 3) != 2)
            ImGui::SameLine();
    }

    // Call controls.
    if (ImGui::Button("Call", ImVec2(120, 32)) && ui.call.can_call(true))
        start_call(ui);
    ImGui::SameLine();
    if (ImGui::Button(ui.call.muted() ? "Unmute" : "Mute", ImVec2(120, 32)) &&
        ui.call.can_mute()) {
        bool muted = !ui.call.muted();
        auto command = make_command(sosip::EngineCommandType::Mute);
        command.muted = muted;
        send(ui, std::move(command));
        ui.call.set_muted(muted);
    }
    ImGui::SameLine();
    if (ImGui::Button("Hang Up", ImVec2(120, 32)) && ui.call.can_hangup()) {
        auto command = make_command(sosip::EngineCommandType::Hangup);
        command.scode = (state == sosip::CallState::IncomingRinging) ? 603 : 0;
        send(ui, std::move(command));
        ui.call.on_ending();
    }
    if (state == sosip::CallState::IncomingRinging) {
        if (ImGui::Button("Accept", ImVec2(120, 32)) && ui.call.can_accept()) {
            send(ui, make_command(sosip::EngineCommandType::Answer));
            ui.call.on_connected(ui.call.peer_uri(), ui.call.peer_name());
            ui.connected_at = std::chrono::steady_clock::now();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reject", ImVec2(120, 32))) {
            auto command = make_command(sosip::EngineCommandType::Hangup);
            command.scode = 603;
            send(ui, std::move(command));
            ui.call.on_ending();
        }
    }

    ImGui::End();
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
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Width = 640;
    desc.BufferDesc.Height = 480;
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
    RECT rect{};
    GetClientRect(hwnd, &rect);
    dx.width = rect.right - rect.left;
    dx.height = rect.bottom - rect.top;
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
}

} // namespace

int run_window() {
    UiState ui;
    std::string error;
    (void)ui.store.load(error);

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"sosipWindow";
    if (!RegisterClassExW(&wc)) {
        std::fprintf(stderr, "error: RegisterClassExW failed\n");
        return 1;
    }

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"sosip", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, 720, 560, nullptr, nullptr,
                                wc.hInstance, nullptr);
    if (!hwnd) {
        std::fprintf(stderr, "error: CreateWindowExW failed\n");
        return 1;
    }
    ui.hwnd = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&ui));

    Dx11 dx;
    if (!dx11_init(hwnd, dx)) {
        DestroyWindow(hwnd);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(dx.device, dx.context);
    dx11_create_rtv(dx);

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    if (!ui.engine.start(hwnd)) {
        std::fprintf(stderr, "error: engine failed to start\n");
        return 1;
    }
    if (ui.selected_account < 0 && !ui.store.accounts.empty())
        select_account_index(ui, 0);

    MSG msg{};
    bool running = true;
    while (running) {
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

        // Recreate the render target when the client size changes.
        RECT rect{};
        GetClientRect(hwnd, &rect);
        int w = rect.right - rect.left;
        int h = rect.bottom - rect.top;
        if ((w != dx.width || h != dx.height) && dx.rtv) {
            if (dx.context)
                dx.context->ClearState();
            if (dx.rtv)
                dx.rtv->Release();
            dx.rtv = nullptr;
            if (SUCCEEDED(dx.swap_chain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0)))
                dx11_create_rtv(dx);
            dx.width = w;
            dx.height = h;
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        draw_ui(ui);
        ImGui::Render();

        if (dx.rtv) {
            const float clear_color[4] = {0.1f, 0.1f, 0.1f, 1.0f};
            dx.context->OMSetRenderTargets(1, &dx.rtv, nullptr);
            dx.context->ClearRenderTargetView(dx.rtv, clear_color);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            dx.swap_chain->Present(1, 0);
        }
        Sleep(16);
    }

    ui.engine.stop();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    dx11_cleanup(dx);
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
