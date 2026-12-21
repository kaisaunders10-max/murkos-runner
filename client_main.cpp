// ---------------------------------------------------------------------------
// mk_browser — standalone server browser (Dear ImGui + DirectX 11).
//
// A normal windowed desktop app. It renders a server list and a Create Server
// form, and talks to the standalone mk_master directory over UDP. It does not
// hook, read, or inject into any other process; ImGui's own InputText handles
// all keyboard input, so there is no OS/input hooking anywhere.
//
// Connect launches an external game client (configurable path) at the selected
// server's address via CreateProcess — see mk_launch.hpp.
// ---------------------------------------------------------------------------

#include "protocol.hpp"
#include "net_client.hpp"

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include <d3d11.h>
#include <tchar.h>

#include "mk_launch.hpp"          // mk::LaunchGame / mk::ExeDir (CreateProcess launcher)

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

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

// ---- persisted Create Server form (MK_ConfigStore equivalent) -------------
struct ConfigStore {
    char name[64]       = "My GTA VI Server";
    char map[64]        = "island";
    int  max_players    = 32;
    int  port           = 30120;
    char master_ip[64]  = "127.0.0.1";
    int  master_port    = 30100;
    char game_path[256] = "GTA6.exe";   // blank/relative = next to mk_browser.exe; or an absolute .exe path

    static const char* path() { return "mk_browser_config.json"; }

    static void copy_str(char* dst, const std::string& s) {
        std::snprintf(dst, 64, "%s", s.c_str());
    }

    void load() {
        std::ifstream f(path());
        if (!f) return;
        try {
            mk::json j;
            f >> j;
            copy_str(name, j.value("name", std::string(name)));
            copy_str(map,  j.value("map",  std::string(map)));
            max_players = j.value("max_players", max_players);
            port        = j.value("port", port);
            copy_str(master_ip, j.value("master_ip", std::string(master_ip)));
            master_port = j.value("master_port", master_port);
            std::snprintf(game_path, sizeof game_path, "%s",
                          j.value("game_path", std::string(game_path)).c_str());
        } catch (...) {}
    }

    bool save() {
        mk::json j{
            {"name", name}, {"map", map},
            {"max_players", max_players}, {"port", port},
            {"master_ip", master_ip}, {"master_port", master_port},
            {"game_path", game_path},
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
                                WS_OVERLAPPEDWINDOW, 100, 100, 960, 620,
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
    std::string launch_status;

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

        // ---- Connect: launch the game at the selected server --------------
        ImGui::BeginDisabled(selected_id.empty());
        if (ImGui::Button("Connect")) {
            net.request_connect(selected_id);          // unchanged: still notifies the master

            for (const auto& s : net.servers()) {
                if (s.id != selected_id) continue;

                namespace fs = std::filesystem;
                fs::path gp = (cfg.game_path[0] ? fs::path(cfg.game_path)
                                                : fs::path(L"GTA6.exe"));
                if (gp.is_relative())                  // resolve next to mk_browser.exe
                    gp = fs::path(mk::ExeDir()) / gp;

                std::string err;
                if (mk::LaunchGame(gp.wstring(), s.ip, s.port, err))   // CreateProcess, -connect ip:port
                    launch_status = "Launching " + gp.filename().string() +
                                    "  -connect " + s.ip + ":" + std::to_string(s.port);
                else
                    launch_status = "Connect failed: " + err;
                break;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("Join target: %s", net.last_connect_target().c_str());
        if (!launch_status.empty()) ImGui::TextUnformatted(launch_status.c_str());

        // ---- Launcher settings (game / launcher executable) ---------------
        ImGui::SeparatorText("Launcher");
        ImGui::InputText("Game path", cfg.game_path, sizeof(cfg.game_path));
        ImGui::SameLine();
        if (ImGui::Button("Save path")) cfg.save();
        ImGui::TextDisabled("Point at GTA6.exe or your launcher .exe. "
                            "A bare name resolves next to mk_browser.exe.");

        // ---- Create Server form + Save ------------------------------------
        ImGui::SeparatorText("Create Server");
        // ImGui::InputText takes keyboard focus and routes keystrokes itself;
        // no OS-level or cross-process input hooking is needed or used.
        ImGui::InputText("Name", cfg.name, sizeof(cfg.name));
        ImGui::InputText("Map",  cfg.map,  sizeof(cfg.map));
        ImGui::InputInt("Max players", &cfg.max_players);
        ImGui::InputInt("Port", &cfg.port);

        if (cfg.max_players < 1)    cfg.max_players = 1;
        if (cfg.max_players > 1024) cfg.max_players = 1024;
        if (cfg.port < 1)           cfg.port = 1;
        if (cfg.port > 65535)       cfg.port = 65535;

        if (ImGui::Button("Create & Save")) {
            mk::ServerInfo s;
            s.name        = cfg.name;
            s.map         = cfg.map;
            s.port        = static_cast<std::uint16_t>(cfg.port);
            s.max_players = cfg.max_players;
            net.request_register(s);   // advertise in the directory
            cfg.save();                // persist the form to disk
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
