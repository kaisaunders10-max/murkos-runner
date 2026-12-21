// ---------------------------------------------------------------------------
// mk_browser — standalone server browser (Dear ImGui + DirectX 11).
//
// A normal windowed desktop app. It renders a server list and a Create Server
// popup, and talks to the standalone mk_master directory over UDP. It does not
// hook, read, or inject into any other process; ImGui's own InputText handles
// all keyboard input, so there is no OS/input hooking anywhere.
//
// Connect opens SixM (GTA VI multiplayer) with the selected server's details to
// paste, and Create Server runs a SixM server on this PC — see sixm.hpp.
// Create Server is a modal popup — see mk_create_server_modal.{h,cpp}.
// ---------------------------------------------------------------------------

#include "protocol.hpp"
#include "net_client.hpp"

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include <d3d11.h>
#include <tchar.h>

#include "sixm.hpp"                      // mk::OpenSixm / mk::SixmHost
#include "mk_create_server_modal.h"      // ShowCreateServerModal / MK_ConsumeCreatedServer

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

// ---- DX11 globals ---------------------------------------------------------
static ID3D11Device*           g_pd3dDevice = nullptr;
static ID3D11DeviceContext*    g_pd3dDeviceContext = nullptr;
static IDXGISwapChain*         g_pSwapChain = nullptr;
static ID3D11RenderTargetView* g_mainRTV = nullptr;

bool CreateDeviceD3D(HWND hWnd);
void CleanupDeviceD3D();
void CreateRenderTarget();
void CleanupRenderTarget();
LRESULT WINAPI WndProc(HWND, UINT, WPARAM, LPARAM);
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ---- browser's own settings (master address + SixM server folder) --------------
// NOTE: this persists to mk_browser_config.json. The Create Server modal keeps
// its own settings separately in %APPDATA%/murkos_runner/config.json.
struct ConfigStore {
    char master_ip[64]  = "127.0.0.1";
    int  master_port    = 30100;
    char server_path[256] = "";          // the extracted SixM server; empty = C:\\SixM (see sixm.hpp)

    static const char* path() { return "mk_browser_config.json"; }

    static void copy_str(char* dst, std::size_t n, const std::string& s) {
        std::snprintf(dst, n, "%s", s.c_str());
    }

    void load() {
        std::ifstream f(path());
        if (!f) return;
        try {
            mk::json j;
            f >> j;
            copy_str(master_ip, sizeof master_ip, j.value("master_ip", std::string(master_ip)));
            master_port = j.value("master_port", master_port);
            copy_str(server_path, sizeof server_path, j.value("server_path", std::string(server_path)));
        } catch (...) {}
    }

    bool save() {
        mk::json j{
            {"master_ip", master_ip}, {"master_port", master_port},
            {"server_path", server_path},
        };
        std::ofstream f(path(), std::ios::trunc);
        if (!f) return false;
        f << j.dump(2);
        return true;
    }
};

int main(int, char**) {
    ConfigStore cfg;
    cfg.load();

    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L,
                       GetModuleHandle(nullptr), nullptr, nullptr, nullptr,
                       nullptr, L"mk_browser", nullptr };
    ::RegisterClassExW(&wc);
    HWND hwnd = ::CreateWindowW(wc.lpszClassName, L"MK Server Browser",
                                WS_OVERLAPPEDWINDOW, 100, 100, 960, 760,
                                nullptr, nullptr, wc.hInstance, nullptr);

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    ::ShowWindow(hwnd, SW_SHOWDEFAULT);
    ::UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    mk::NetClient net;
    net.start(cfg.master_ip, static_cast<std::uint16_t>(cfg.master_port));

    std::string selected_id;
    std::string action_status;
    mk::ServerInfo join;                 // the server Connect was pressed for; no key: none
    enum class HostState { Off, Starting, Running };
    HostState      host_state = HostState::Off;
    mk::SixmHost   host;                 // the SixM server started with Create Server
    mk::ServerInfo hosted;               // how it goes in the list
    std::filesystem::path sixm_dir, sixm_serverdir;   // empty when not on this PC
    double next_sixm_look = 0.0, next_host_look = 0.0;
    bool        show_create = false;     // drives the Create Server modal

    bool done = false;
    while (!done) {
        MSG msg;
        while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // One full-window panel.
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("MK Server Browser", nullptr,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);

        ImGui::Text("Master: %s:%d", cfg.master_ip, cfg.master_port);
        ImGui::SameLine();
        ImGui::TextColored(net.connected() ? ImVec4(0.4f, 0.9f, 0.4f, 1.f)
                                           : ImVec4(0.9f, 0.6f, 0.3f, 1.f),
                           "[%s]", net.status().c_str());
        ImGui::SameLine();
        if (ImGui::Button("Refresh")) net.request_refresh();
        ImGui::SameLine();
        if (ImGui::Button("Create Server...")) show_create = true;

        ImGui::Separator();

        // ---- server list --------------------------------------------------
        if (ImGui::BeginTable("servers", 5,
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
                ImVec2(0, 300))) {
            ImGui::TableSetupColumn("Name");
            ImGui::TableSetupColumn("Map");
            ImGui::TableSetupColumn("Players");
            ImGui::TableSetupColumn("Address");
            ImGui::TableSetupColumn("ID");
            ImGui::TableHeadersRow();

            for (const auto& s : net.servers()) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                bool sel = (s.id == selected_id);
                if (ImGui::Selectable(s.name.c_str(), sel,
                                      ImGuiSelectableFlags_SpanAllColumns))
                    selected_id = s.id;
                ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(s.map.c_str());
                ImGui::TableSetColumnIndex(2); ImGui::Text("%d / %d", s.players, s.max_players);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%s:%u", s.ip.c_str(), s.port);
                ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(s.id.c_str());
            }
            ImGui::EndTable();
        }

        // ---- Connect: open SixM, with what it asks for ready to paste -----
        ImGui::BeginDisabled(selected_id.empty());
        if (ImGui::Button("Connect")) {
            net.request_connect(selected_id);          // unchanged: still notifies the master

            join = {};
            action_status = "Connect failed: that server is no longer in the list.";
            for (const auto& s : net.servers()) {
                if (s.id != selected_id) continue;
                in_addr parsed{};
                std::string err;
                if (s.port == 0 || inet_pton(AF_INET, s.ip.c_str(), &parsed) != 1 || !mk::IsSixmKey(s.key))
                    action_status = "Connect failed: " + s.name + " is not a SixM server (it has no TLS key in the list).";
                else {
                    join = s;                          // shown below even when SixM cannot be opened
                    ImGui::SetClipboardText(s.key.c_str());
                    action_status = mk::OpenSixm(sixm_dir, err)
                        ? "Opening SixM. The TLS key is copied."
                        : "Connect failed: " + err;
                }
                break;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("Join target: %s", net.last_connect_target().c_str());
        if (!action_status.empty()) ImGui::TextWrapped("%s", action_status.c_str());

        if (!join.key.empty()) {
            ImGui::SeparatorText(("Join " + join.name).c_str());
            ImGui::TextWrapped("In SixM open Saved Servers > Direct connect, fill in these three and press Save and connect. "
                               "SixM keeps the server, so you only do this once.");
            const std::string port = std::to_string(join.port);
            const std::pair<const char*, const std::string*> rows[] = {
                {"Address", &join.ip}, {"Port", &port}, {"TLS key", &join.key}};
            for (const auto& [label, value] : rows) {
                ImGui::PushID(label);
                if (ImGui::Button("Copy")) ImGui::SetClipboardText(value->c_str());
                ImGui::SameLine();
                ImGui::Text("%s: %s", label, value->c_str());
                ImGui::PopID();
            }
        }

        // ---- the SixM server started from here ----------------------------
        const double now = ImGui::GetTime();
        if (host_state != HostState::Off && !host.running()) {   // stopped in its own window, or it never got going
            net.request_forget(host.port());
            action_status = "Your server \"" + host.name() + "\" has stopped.";
            host_state = HostState::Off;
        }
        if (host_state == HostState::Starting && now >= next_host_look) {
            next_host_look = now + 1.0;
            if (const std::string key = host.ready_key(); !key.empty()) {   // only a server players can reach goes in the list
                hosted.key = key;
                net.request_register(hosted);
                net.request_refresh();
                host_state = HostState::Running;
                action_status = net.connected() ? "Your server is up and in the list."
                                                : "Your server is up, but it is not in the list: mk_master is not running.";
            }
        }
        if (host_state != HostState::Off) {
            ImGui::SeparatorText("Your server");
            if (host_state == HostState::Starting)
                ImGui::TextWrapped("%s is starting on port %d. Its own window may ask you something: answer it there.",
                                   host.name().c_str(), host.port());
            else
                ImGui::TextWrapped("%s is running on port %d. To stop it, press Ctrl+C in its own window so it saves.",
                                   host.name().c_str(), host.port());
        }

        // ---- SixM on this PC ----------------------------------------------
        if (now >= next_sixm_look) {                   // it may be installed while this window is open
            sixm_dir       = mk::FindSixmDir();
            sixm_serverdir = mk::FindSixmServerDir(cfg.server_path);
            next_sixm_look = now + 2.0;
        }
        const ImVec4 good(0.4f, 0.9f, 0.4f, 1.f), missing(0.9f, 0.6f, 0.3f, 1.f);
        ImGui::SeparatorText("SixM (GTA VI multiplayer)");
        ImGui::TextColored(sixm_dir.empty() ? missing : good, "%s",
                           sixm_dir.empty() ? "SixM: not installed. Get it from sixm.win/download"
                                            : ("SixM: " + mk::detail::Narrow(sixm_dir.wstring())).c_str());
        ImGui::TextColored(sixm_serverdir.empty() ? missing : good, "%s",
                           sixm_serverdir.empty() ? "SixM server: not found. Only needed to host: sixm.win/developers/downloads"
                                                  : ("SixM server: " + mk::detail::Narrow(sixm_serverdir.wstring())).c_str());
        ImGui::InputText("Server folder", cfg.server_path, sizeof(cfg.server_path));
        ImGui::SameLine();
        if (ImGui::Button("Save path")) { cfg.save(); next_sixm_look = 0.0; }
        ImGui::TextDisabled("Where you extracted the SixM server. Leave empty for C:\\SixM.");

        // ---- Create Server (modal popup) ----------------------------------
        ShowCreateServerModal(&show_create);           // must be called every frame

        MK_ServerConfig created;
        if (MK_ConsumeCreatedServer(created)) {         // true the frame after Start
            std::string err;
            if (host.start(sixm_serverdir, created.name, created.port, created.maxPlayers, err)) {
                hosted             = {};
                hosted.name        = host.name();
                hosted.map         = created.map;
                hosted.port        = created.port;
                hosted.max_players = created.maxPlayers;
                host_state         = HostState::Starting;
                action_status.clear();
            } else {
                action_status = "Create Server failed: " + err;
            }
        }

        ImGui::End();

        // ---- present -------------------------------------------------------
        ImGui::Render();
        const float clear[4] = { 0.06f, 0.07f, 0.09f, 1.0f };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRTV, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRTV, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_pSwapChain->Present(1, 0);  // vsync
    }

    net.stop();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

// ---- DX11 helpers (adapted from the Dear ImGui Win32/DX11 example) --------
bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
        D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &got, &g_pd3dDeviceContext);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
            D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &got, &g_pd3dDeviceContext);
    if (hr != S_OK) return false;
    CreateRenderTarget();
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain)        { g_pSwapChain->Release();        g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice)        { g_pd3dDevice->Release();        g_pd3dDevice = nullptr; }
}

void CreateRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (backBuffer) {
        g_pd3dDevice->CreateRenderTargetView(backBuffer, nullptr, &g_mainRTV);
        backBuffer->Release();
    }
}

void CleanupRenderTarget() {
    if (g_mainRTV) { g_mainRTV->Release(); g_mainRTV = nullptr; }
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;
    switch (msg) {
    case WM_SIZE:
        if (g_pd3dDevice && wParam != SIZE_MINIMIZED) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, (UINT)LOWORD(lParam), (UINT)HIWORD(lParam),
                                        DXGI_FORMAT_UNKNOWN, 0);
            CreateRenderTarget();
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;  // disable ALT menu
        break;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}
