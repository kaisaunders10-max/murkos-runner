// mk_create_server_modal.cpp
#include "mk_create_server_modal.h"

#include "imgui.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <filesystem>

using nlohmann::json;
namespace fs = std::filesystem;

// ---- MK_ServerConfig <-> JSON --------------------------------------------
json MK_ServerConfig::toJson() const {
    return json{
        {"name",        name},
        {"port",        port},
        {"max_players", maxPlayers},
        {"map",         map},
        {"password",    password},   // NOTE: plaintext on disk (see saveConfig note)
        {"region",      region},
        {"open_to_network", openToNetwork},
    };
}

MK_ServerConfig MK_ServerConfig::fromJson(const json& j) {
    MK_ServerConfig c;
    c.name       = j.value("name", std::string("My Server"));
    c.port       = static_cast<std::uint16_t>(j.value("port", 7788));
    c.maxPlayers = j.value("max_players", 32);
    c.map        = j.value("map", std::string("island"));
    c.password   = j.value("password", std::string());
    c.region     = j.value("region", std::string("EU"));
    c.openToNetwork = j.value("open_to_network", false);
    return c;
}

// ---- config path ----------------------------------------------------------
std::string MK_ConfigPath() {
    const char* appdata = std::getenv("APPDATA");           // ...\AppData\Roaming
    fs::path base = appdata ? fs::path(appdata) : fs::temp_directory_path();
    return (base / "murkos_runner" / "config.json").string();
}

// ---- modal state (immediate-mode, so it persists across frames) -----------
namespace {

const char* kRegions[] = { "EU", "NA-East", "NA-West", "Asia", "OCE", "SA" };

struct ModalState {
    char  name[64]     = "My Server";
    int   port         = 7788;
    int   maxPlayers   = 32;
    char  map[64]      = "island";
    char  password[64] = "";
    int   regionIdx    = 0;
    bool  openToNetwork = false;

    bool            ready = false;    // Start pressed -> result available once
    MK_ServerConfig result;
    std::string     saveError;
};
ModalState g_s;

bool saveConfig(const MK_ServerConfig& cfg, std::string& err) {
    const fs::path p = MK_ConfigPath();
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    if (ec) { err = "Could not create folder: " + ec.message(); return false; }

    std::ofstream f(p, std::ios::trunc | std::ios::binary);
    if (!f) { err = "Could not open " + p.string(); return false; }
    f << cfg.toJson().dump(2);
    if (!f)  { err = "Write failed: " + p.string(); return false; }
    return true;
}

void loadConfigIntoFields() {
    std::ifstream f(MK_ConfigPath());
    if (!f) return;
    try {
        json j; f >> j;
        const MK_ServerConfig c = MK_ServerConfig::fromJson(j);
        std::snprintf(g_s.name,     sizeof g_s.name,     "%s", c.name.c_str());
        g_s.port       = c.port;
        g_s.maxPlayers = c.maxPlayers;
        std::snprintf(g_s.map,      sizeof g_s.map,      "%s", c.map.c_str());
        std::snprintf(g_s.password, sizeof g_s.password, "%s", c.password.c_str());
        g_s.openToNetwork = c.openToNetwork;
        g_s.regionIdx = 0;
        for (int i = 0; i < IM_ARRAYSIZE(kRegions); ++i)
            if (c.region == kRegions[i]) { g_s.regionIdx = i; break; }
    } catch (...) {
        // malformed config -> keep defaults
    }
}

} // namespace

// ---- the modal ------------------------------------------------------------
void ShowCreateServerModal(bool* p_open) {
    static bool opened = false;

    if (p_open && *p_open && !opened) {          // rising edge: caller asked to open
        ImGui::OpenPopup("Create Server");
        loadConfigIntoFields();
        g_s.saveError.clear();
        opened = true;
    }
    if (p_open && !*p_open) opened = false;       // external close -> reset edge

    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));

    if (ImGui::BeginPopupModal("Create Server", p_open, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::InputText("Name", g_s.name, sizeof g_s.name);

        ImGui::InputInt("Port", &g_s.port);
        if (g_s.port < 1)     g_s.port = 1;
        if (g_s.port > 65535) g_s.port = 65535;

        ImGui::InputInt("Max players", &g_s.maxPlayers);
        if (g_s.maxPlayers < 1)    g_s.maxPlayers = 1;
        if (g_s.maxPlayers > 255)  g_s.maxPlayers = 255;    // VI:MP's limit

        ImGui::InputText("Map", g_s.map, sizeof g_s.map);
        ImGui::InputText("Password", g_s.password, sizeof g_s.password,
                         ImGuiInputTextFlags_Password);
        ImGui::Combo("Region", &g_s.regionIdx, kRegions, IM_ARRAYSIZE(kRegions));
        ImGui::Checkbox("Let other people join (opens this port on your network)", &g_s.openToNetwork);

        ImGui::Separator();

        if (ImGui::Button("Start", ImVec2(120, 0))) {
            if (g_s.map[0] == '\0' || g_s.name[0] == '\0') {
                g_s.saveError = "Name and Map can't be empty.";
            } else {
                MK_ServerConfig cfg;
                cfg.name       = g_s.name;
                cfg.port       = static_cast<std::uint16_t>(g_s.port);
                cfg.maxPlayers = g_s.maxPlayers;
                cfg.map        = g_s.map;
                cfg.password   = g_s.password;
                cfg.region     = kRegions[g_s.regionIdx];
                cfg.openToNetwork = g_s.openToNetwork;

                if (saveConfig(cfg, g_s.saveError)) {
                    g_s.result = cfg;
                    g_s.ready  = true;                // client picks this up next poll
                    if (p_open) *p_open = false;
                    opened = false;
                    ImGui::CloseCurrentPopup();
                }
                // on failure: keep the modal open, saveError shown below
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120, 0))) {
            if (p_open) *p_open = false;
            opened = false;
            ImGui::CloseCurrentPopup();
        }

        if (!g_s.saveError.empty())
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", g_s.saveError.c_str());

        ImGui::EndPopup();
    }
}

bool MK_ConsumeCreatedServer(MK_ServerConfig& out) {
    if (!g_s.ready) return false;
    out = g_s.result;
    g_s.ready = false;                           // consume once
    return true;
}
