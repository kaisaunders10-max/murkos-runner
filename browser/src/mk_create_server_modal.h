#pragma once
// mk_create_server_modal.h - "Create Server" popup for mk_browser (Dear ImGui).
//
// Immediate-mode: call ShowCreateServerModal(&open) every frame. On Start it saves
// the config to %APPDATA%/murkos_runner/config.json and hands it back via
// MK_ConsumeCreatedServer() so the client can register it and bind its UDP socket.

#include <string>
#include <cstdint>
#include <nlohmann/json.hpp>

struct MK_ServerConfig {
    std::string   name       = "My Server";
    std::uint16_t port       = 7788;   // VI:MP's usual port
    int           maxPlayers = 32;
    std::string   map        = "island";
    std::string   password;              // plaintext on disk; see note in the .cpp
    std::string   region     = "EU";
    bool          openToNetwork = false; // false: only this PC can join

    nlohmann::json         toJson() const;
    static MK_ServerConfig fromJson(const nlohmann::json& j);
};

// Call EVERY frame (even while closed). Set *p_open = true to open it; the function
// sets *p_open = false when the user clicks Start or Cancel, or dismisses the popup.
void ShowCreateServerModal(bool* p_open);

// Poll right after ShowCreateServerModal(): returns true exactly once after Start
// was clicked, copying the saved config into 'out'. Returns false otherwise.
bool MK_ConsumeCreatedServer(MK_ServerConfig& out);

// Absolute path to %APPDATA%/murkos_runner/config.json
std::string MK_ConfigPath();
