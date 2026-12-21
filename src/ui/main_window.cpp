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
    std::vector<std::string> log_lines;
};

void add_log(UiState &ui, std::string line) {
    ui.log_lines.push_back(std::move(line));
    while (ui.log_lines.size() > 200)
        ui.log_lines.erase(ui.log_lines.begin());
}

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
                add_log(*ui, "Engine ready");
                break;
            case sosip::EngineEventType::EngineError:
                ui->status_text = "Error: " + e.text;
                add_log(*ui, "Error: " + e.text);
                break;
            case sosip::EngineEventType::RegistrationChanged:
                ui->registered = e.registered;
                ui->registering = e.registering;
                if (e.registered)
                    add_log(*ui, "Registered");
                else if (e.registering)
                    add_log(*ui, "Registering...");
                else
                    add_log(*ui, e.text.empty() ? "Registration failed"
                                                : "Registration failed: " + e.text);
                if (!e.registered && !e.registering && !e.text.empty())
                    ui->status_text = "Registration failed: " + e.text;
                break;
            case sosip::EngineEventType::IncomingCall:
                ui->call.on_incoming(e.peer_uri, e.peer_name);
                add_log(*ui, "Incoming call from " +
                                 (e.peer_name.empty() ? e.peer_uri : e.peer_name));
                break;
            case sosip::EngineEventType::OutgoingCall:
                ui->call.on_outgoing(e.peer_uri, e.peer_name);
                add_log(*ui, "Outgoing call to " +
                                 (e.peer_name.empty() ? e.peer_uri : e.peer_name));
                break;
            case sosip::EngineEventType::Ringing:
                ui->call.on_ringing();
                add_log(*ui, "Ringing");
                break;
            case sosip::EngineEventType::Connected:
                ui->call.on_connected(e.peer_uri, e.peer_name);
                ui->connected_at = std::chrono::steady_clock::now();
                add_log(*ui, "Connected to " +
                                 (e.peer_name.empty() ? e.peer_uri : e.peer_name));
                break;
            case sosip::EngineEventType::CallClosed:
                ui->call.on_closed(e.text);
                add_log(*ui, e.text.empty() ? "Call closed" : "Call closed: " + e.text);
                break;
            case sosip::EngineEventType::CallFailed:
                ui->call.on_failed(e.text.empty() ? "call failed" : e.text);
                add_log(*ui, "Call failed: " +
                                 (e.text.empty() ? std::string("call failed") : e.text));
                break;
            case sosip::EngineEventType::DeviceList: {
                ui->sources.clear();
                ui->players.clear();
                for (auto &d : e.devices)
                    (d.kind == sosip::DeviceKind::Source ? ui->sources : ui->players)
                        .push_back(std::move(d));
                add_log(*ui, "Devices loaded: " + std::to_string(ui->sources.size()) +
                                 " sources, " + std::to_string(ui->players.size()) +
                                 " players");
                break;
            }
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

void section_heading(const char *text, ImVec4 color) {
    ImGui::TextColored(color, "%s", text);
    ImGui::Separator();
}

void apply_theme() {
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.FramePadding = ImVec2(8, 6);
    style.WindowPadding = ImVec2(14, 12);
    style.ItemSpacing = ImVec2(8, 8);
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.TabRounding = 6.0f;
    ImGui::GetIO().FontGlobalScale = 1.15f;

    const ImVec4 cream(251.0f / 255, 246.0f / 255, 238.0f / 255, 1.0f);
    const ImVec4 border(217.0f / 255, 207.0f / 255, 192.0f / 255, 1.0f);
    const ImVec4 white(1.0f, 1.0f, 1.0f, 1.0f);
    const ImVec4 teal_hover(234.0f / 255, 246.0f / 255, 247.0f / 255, 1.0f);
    const ImVec4 teal_active(216.0f / 255, 239.0f / 255, 241.0f / 255, 1.0f);
    const ImVec4 dark_text(43.0f / 255, 43.0f / 255, 43.0f / 255, 1.0f);
    ImGuiStyle &s = style;
    (void)s;
    style.Colors[ImGuiCol_WindowBg] = cream;
    style.Colors[ImGuiCol_ChildBg] = cream;
    style.Colors[ImGuiCol_PopupBg] = white;
    style.Colors[ImGuiCol_Border] = border;
    style.Colors[ImGuiCol_FrameBg] = white;
    style.Colors[ImGuiCol_FrameBgHovered] = teal_hover;
    style.Colors[ImGuiCol_FrameBgActive] = teal_active;
    style.Colors[ImGuiCol_Text] = dark_text;
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(154.0f / 255, 147.0f / 255, 138.0f / 255, 1.0f);
    style.Colors[ImGuiCol_Button] = ImVec4(232.0f / 255, 226.0f / 255, 214.0f / 255, 1.0f);
    style.Colors[ImGuiCol_ButtonHovered] = teal_hover;
    style.Colors[ImGuiCol_ButtonActive] = teal_active;
    style.Colors[ImGuiCol_Header] = teal_hover;
    style.Colors[ImGuiCol_HeaderHovered] = teal_active;
    style.Colors[ImGuiCol_HeaderActive] = teal_active;
    style.Colors[ImGuiCol_Tab] = teal_hover;
    style.Colors[ImGuiCol_TabHovered] = teal_active;
    style.Colors[ImGuiCol_TabSelected] = white;
    style.Colors[ImGuiCol_TabDimmed] = cream;
    style.Colors[ImGuiCol_TabDimmedSelected] = white;
    style.Colors[ImGuiCol_CheckMark] = ImVec4(31.0f / 255, 168.0f / 255, 184.0f / 255, 1.0f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(31.0f / 255, 168.0f / 255, 184.0f / 255, 1.0f);
    style.Colors[ImGuiCol_ScrollbarBg] = cream;
    style.Colors[ImGuiCol_ScrollbarGrab] = ImVec4(217.0f / 255, 207.0f / 255, 192.0f / 255, 1.0f);
}

void draw_account_settings(UiState &ui) {
    section_heading("ACCOUNT SETTINGS", ImVec4(122.0f / 255, 107.0f / 255, 168.0f / 255, 1.0f));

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

std::string device_name(const std::vector<sosip::WasapiDevice> &devices,
                        const std::string &id) {
    if (id.empty())
        return "Default";
    for (const auto &d : devices)
        if (d.id == id)
            return device_label(d);
    return id;
}

std::string account_label(const sosip::Account &a) {
    return a.display_name.empty() ? a.login + "@" + a.server
                                  : a.display_name;
}

void draw_phone_tab(UiState &ui, const sosip::CallState &state) {
    // Top card: registration, account combo, number entry, status.
    if (ImGui::BeginChild("phone_top", ImVec2(0, 180), true)) {
        ImVec4 reg_color(0.6f, 0.6f, 0.6f, 1.0f);
        std::string reg_text = "No account selected";
        if (ui.selected_account >= 0) {
            if (ui.registered) {
                reg_color = ImVec4(0.35f, 0.75f, 0.4f, 1.0f);
                reg_text = "Registered";
            } else if (ui.registering) {
                reg_color = ImVec4(0.9f, 0.7f, 0.25f, 1.0f);
                reg_text = "Registering...";
            } else {
                reg_color = ImVec4(0.85f, 0.4f, 0.4f, 1.0f);
                reg_text = "Not registered";
            }
        }
        ImGui::TextColored(reg_color, "%s %s", "\xE2\x97\x8F", reg_text.c_str());
        if (!ui.store.accounts.empty()) {
            std::vector<std::string> labels;
            for (const auto &a : ui.store.accounts)
                labels.push_back(a.display_name.empty()
                                     ? a.login + "@" + a.server
                                     : a.display_name + " (" + a.login + "@" + a.server + ")");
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
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 14));
        bool enter = ImGui::InputText("Number", ui.number, sizeof(ui.number),
                                      ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopStyleVar();
        if (enter && ui.call.can_call(true))
            start_call(ui);
        std::string status;
        switch (state) {
        case sosip::CallState::Idle: status = "Idle"; break;
        case sosip::CallState::IncomingRinging:
            status = "Incoming call from " +
                     (ui.call.peer_name().empty() ? ui.call.peer_uri()
                                                  : ui.call.peer_name());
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
    }
    ImGui::EndChild();

    section_heading("AUDIO", ImVec4(184.0f / 255, 87.0f / 255, 107.0f / 255, 1.0f));
    if (ImGui::BeginChild("audio_card", ImVec2(0, 100), true)) {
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
    }
    ImGui::EndChild();

    section_heading("KEYPAD", ImVec4(122.0f / 255, 107.0f / 255, 168.0f / 255, 1.0f));
    const char *keys[] = {"1", "2 ABC", "3 DEF", "4 GHI", "5 JKL",
                          "6 MNO", "7 PQRS", "8 TUV", "9 WXYZ", "*", "0", "#"};
    float avail = ImGui::GetContentRegionAvail().x;
    float btn_w = (avail - 2.0f * ImGui::GetStyle().ItemSpacing.x) / 3.0f;
    if (btn_w < 40.0f)
        btn_w = 40.0f;
    for (int i = 0; i < 12; ++i) {
        if (ImGui::Button(keys[i], ImVec2(btn_w, 56))) {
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

    ImGui::Spacing();
    const ImVec4 teal(46.0f / 255, 197.0f / 255, 214.0f / 255, 1.0f);
    const ImVec4 red(198.0f / 255, 91.0f / 255, 91.0f / 255, 1.0f);
    const ImVec4 white(1.0f, 1.0f, 1.0f, 1.0f);
    const ImVec4 amber(217.0f / 255, 164.0f / 255, 65.0f / 255, 1.0f);
    float ctrl_w = (avail - 2.0f * ImGui::GetStyle().ItemSpacing.x) / 3.0f;
    if (state == sosip::CallState::IncomingRinging) {
        ImGui::PushStyleColor(ImGuiCol_Button, teal);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(31.0f / 255, 168.0f / 255, 184.0f / 255, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(24.0f / 255, 140.0f / 255, 154.0f / 255, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, white);
        bool accept = ImGui::Button("Accept", ImVec2(ctrl_w, 40));
        ImGui::PopStyleColor(4);
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, red);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(178.0f / 255, 74.0f / 255, 74.0f / 255, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(160.0f / 255, 62.0f / 255, 62.0f / 255, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, white);
        bool reject = ImGui::Button("Reject", ImVec2(ctrl_w, 40));
        ImGui::PopStyleColor(4);
        if (accept && ui.call.can_accept()) {
            send(ui, make_command(sosip::EngineCommandType::Answer));
            ui.call.on_connected(ui.call.peer_uri(), ui.call.peer_name());
            ui.connected_at = std::chrono::steady_clock::now();
        }
        if (reject) {
            auto command = make_command(sosip::EngineCommandType::Hangup);
            command.scode = 603;
            send(ui, std::move(command));
            ui.call.on_ending();
        }
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, teal);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(31.0f / 255, 168.0f / 255, 184.0f / 255, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(24.0f / 255, 140.0f / 255, 184.0f / 255, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, white);
        bool call_pressed = ImGui::Button("Call", ImVec2(ctrl_w, 40));
        ImGui::PopStyleColor(4);
        ImGui::SameLine();
        if (ui.call.muted()) {
            ImGui::PushStyleColor(ImGuiCol_Button, amber);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(196.0f / 255, 148.0f / 255, 48.0f / 255, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(180.0f / 255, 135.0f / 255, 40.0f / 255, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, white);
        }
        bool mute_pressed = ImGui::Button(ui.call.muted() ? "Unmute" : "Mute",
                                          ImVec2(ctrl_w, 40));
        if (ui.call.muted())
            ImGui::PopStyleColor(4);
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, red);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(178.0f / 255, 74.0f / 255, 74.0f / 255, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(160.0f / 255, 62.0f / 255, 62.0f / 255, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, white);
        bool hangup_pressed = ImGui::Button("Hang Up", ImVec2(ctrl_w, 40));
        ImGui::PopStyleColor(4);
        if (call_pressed && ui.call.can_call(true))
            start_call(ui);
        if (mute_pressed && ui.call.can_mute()) {
            bool muted = !ui.call.muted();
            auto command = make_command(sosip::EngineCommandType::Mute);
            command.muted = muted;
            send(ui, std::move(command));
            ui.call.set_muted(muted);
        }
        if (hangup_pressed && ui.call.can_hangup()) {
            auto command = make_command(sosip::EngineCommandType::Hangup);
            command.scode = (state == sosip::CallState::IncomingRinging) ? 603 : 0;
            send(ui, std::move(command));
            ui.call.on_ending();
        }
    }
}

void draw_account_tab(UiState &ui) {
    section_heading("SELECTED ACCOUNT", ImVec4(184.0f / 255, 87.0f / 255, 107.0f / 255, 1.0f));
    if (ui.selected_account >= 0 &&
        static_cast<std::size_t>(ui.selected_account) < ui.store.accounts.size()) {
        const auto &a = ui.store.accounts[static_cast<std::size_t>(ui.selected_account)];
        ImGui::Text("Display name: %s", a.display_name.c_str());
        ImGui::Text("Login: %s", a.login.c_str());
        ImGui::Text("Server: %s:%d", a.server.c_str(), a.port);
        ImGui::Text("Transport: %s", a.transport.c_str());
        ImGui::Text("Auth user: %s", a.effective_auth_user().c_str());
        ImGui::Text("Regint: %d", a.regint);
        ImGui::Text("Microphone: %s", device_name(ui.sources, a.audio_source_dev).c_str());
        ImGui::Text("Speaker: %s", device_name(ui.players, a.audio_player_dev).c_str());
    } else {
        ImGui::TextDisabled("No account selected");
    }
    draw_account_settings(ui);
}

void draw_logs_tab(UiState &ui) {
    section_heading("EVENT LOG", ImVec4(122.0f / 255, 107.0f / 255, 168.0f / 255, 1.0f));
    if (ImGui::Button("Clear")) {
        ui.log_lines.clear();
    }
    ImGui::BeginChild("logs", ImVec2(0, 0), true,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar);
    for (const auto &line : ui.log_lines)
        ImGui::TextUnformatted(line.c_str());
    if (!ui.log_lines.empty())
        ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
}

void draw_ui(UiState &ui) {
    ImGui::SetNextWindowSize(ImVec2(560, 720), ImGuiCond_Once);
    ImGui::Begin("sosip", nullptr,
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    const auto &state = ui.call.state();
    if (ImGui::BeginTabBar("main")) {
        if (ImGui::BeginTabItem("Phone")) {
            draw_phone_tab(ui, state);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Account")) {
            draw_account_tab(ui);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Logs")) {
            draw_logs_tab(ui);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    ImVec4 dot_color(0.6f, 0.6f, 0.6f, 1.0f);
    std::string dot_text = "Offline";
    if (ui.selected_account < 0) {
        dot_text = "No account";
    } else if (ui.registered) {
        dot_color = ImVec4(0.35f, 0.75f, 0.4f, 1.0f);
        dot_text = "Online";
    } else if (ui.registering) {
        dot_color = ImVec4(0.9f, 0.7f, 0.25f, 1.0f);
        dot_text = "Registering...";
    } else {
        dot_color = ImVec4(0.85f, 0.4f, 0.4f, 1.0f);
    }
    ImGui::TextColored(dot_color, "%s %s", "\xE2\x97\x8F", dot_text.c_str());
    ImGui::SameLine();
    if (ui.selected_account >= 0 &&
        static_cast<std::size_t>(ui.selected_account) < ui.store.accounts.size()) {
        ImGui::Text("%s", account_label(
                          ui.store.accounts[static_cast<std::size_t>(ui.selected_account)])
                          .c_str());
    } else {
        ImGui::TextDisabled("--");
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
                                CW_USEDEFAULT, CW_USEDEFAULT, 560, 720, nullptr, nullptr,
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
    apply_theme();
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
            const float clear_color[4] = {251.0f / 255.0f, 246.0f / 255.0f,
                                           238.0f / 255.0f, 1.0f};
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
