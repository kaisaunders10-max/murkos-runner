#pragma once
#include <string>
#include <cstdint>
#include <nlohmann/json.hpp>

// ---------------------------------------------------------------------------
// Shared wire protocol for the MK standalone server browser.
//
// One JSON object per UDP datagram (UTF-8). UDP preserves datagram
// boundaries, so no length framing is required. Every object has a "type".
//
//   client -> server:
//     hello        open a session (handshake step 1)
//     heartbeat    keep a session / a registered server alive
//     register     advertise a server in the directory ("Create Server")
//     list         ask for the current directory
//     connect      ask the directory for an entry's join address
//   server -> client:
//     hello_ack    carries a session id (handshake step 2)
//     register_ack echoes the assigned server id
//     list_resp    directory contents
//     connect_resp the address to join
//     error        human-readable failure
// ---------------------------------------------------------------------------

namespace mk {

using json = nlohmann::json;

constexpr int kProtocolVersion = 1;

struct ServerInfo {
    std::string id;
    std::string name;
    std::string map;
    std::string ip;
    std::uint16_t port = 0;
    int players = 0;
    int max_players = 0;
    std::string key;       // a SixM server's TLS key ("sha256/..."), which players need to join it

    json to_json() const {
        return json{
            {"id", id}, {"name", name}, {"map", map},
            {"ip", ip}, {"port", port},
            {"players", players}, {"max_players", max_players},
            {"key", key},
        };
    }

    static ServerInfo from_json(const json& j) {
        ServerInfo s;
        s.id          = j.value("id", "");
        s.name        = j.value("name", "");
        s.map         = j.value("map", "");
        s.ip          = j.value("ip", "");
        s.port        = static_cast<std::uint16_t>(j.value("port", 0));
        s.players     = j.value("players", 0);
        s.max_players = j.value("max_players", 0);
        s.key         = j.value("key", "");
        return s;
    }
};

} // namespace mk
