// ---------------------------------------------------------------------------
// mk_master — standalone UDP directory / heartbeat server.
//
// A plain console process. It owns the heartbeat/handshake protocol and keeps
// an in-memory directory of servers that have registered. It does not touch
// any game and injects into nothing; it is just a UDP service you run
// yourself (locally or on a VPS).
//
//   usage: mk_master [listen_port]   (default 30100)
// ---------------------------------------------------------------------------

#include "protocol.hpp"
#include "net.hpp"
#include "sixm_text.hpp"

#include <chrono>
#include <iostream>
#include <random>
#include <string>
#include <unordered_map>

using namespace std::chrono;
using mk::json;

namespace {

std::string gen_id(const std::string& prefix) {
    static std::mt19937_64 rng{std::random_device{}()};
    static const char* hex = "0123456789abcdef";
    std::string s = prefix;
    for (int i = 0; i < 12; ++i) s += hex[rng() & 0xF];
    return s;
}

struct Record {
    mk::ServerInfo info;
    steady_clock::time_point last_seen;
};

} // namespace

int main(int argc, char** argv) {
    const std::uint16_t port =
        (argc > 1) ? static_cast<std::uint16_t>(std::stoi(argv[1])) : 30100;
    constexpr auto kTtl = seconds(30);   // forget servers silent for 30s

    try {
        mk::net_init();
        mk::UdpSocket sock;
        sock.open();
        sock.bind("0.0.0.0", port);
        sock.set_recv_timeout(1000);     // wake ~1x/s to prune

        std::cout << "[mk-master] listening on udp/" << port << "\n";

        std::unordered_map<std::string, Record> servers;  // server_id -> record
        auto last_prune = steady_clock::now();

        for (;;) {
            std::string raw;
            mk::Endpoint from;

            if (sock.recv_from(raw, from)) {
                json msg;
                try { msg = json::parse(raw); }
                catch (...) { continue; }   // ignore malformed datagrams

                const std::string type = msg.value("type", "");

                if (type == "hello") {
                    json ack{{"type", "hello_ack"},
                             {"session", gen_id("sess_")},
                             {"ver", mk::kProtocolVersion}};
                    sock.send_to(ack.dump(), from);
                }
                else if (type == "register") {
                    mk::ServerInfo si;
                    si.id          = gen_id("srv_");
                    si.name        = msg.value("name", "Unnamed");
                    si.map         = msg.value("map", "");
                    si.ip          = from.ip();  // trust the source, not the claim
                    si.port        = static_cast<std::uint16_t>(msg.value("port", 0));
                    si.max_players = msg.value("max_players", 0);
                    si.players     = 0;
                    si.key         = mk::FindSixmKey(msg.value("key", ""));   // only a real key, nothing else
                    servers[si.id] = Record{si, steady_clock::now()};

                    json ack{{"type", "register_ack"}, {"server_id", si.id}, {"port", si.port}};
                    sock.send_to(ack.dump(), from);
                    std::cout << "[mk-master] + " << si.name << " (" << si.id
                              << ") @ " << si.ip << ":" << si.port << "\n";
                }
                else if (type == "heartbeat") {
                    const std::string id = msg.value("server_id", "");
                    auto it = servers.find(id);
                    if (it != servers.end()) {
                        it->second.last_seen = steady_clock::now();
                        if (msg.contains("players"))
                            it->second.info.players = msg.value("players", 0);
                    }
                }
                else if (type == "list") {
                    json arr = json::array();
                    for (auto& [id, rec] : servers) arr.push_back(rec.info.to_json());
                    sock.send_to(json{{"type", "list_resp"}, {"servers", arr}}.dump(), from);
                }
                else if (type == "connect") {
                    const std::string id = msg.value("server_id", "");
                    auto it = servers.find(id);
                    if (it != servers.end()) {
                        sock.send_to(json{{"type", "connect_resp"}, {"ok", true},
                                          {"ip", it->second.info.ip},
                                          {"port", it->second.info.port}}.dump(), from);
                    } else {
                        sock.send_to(json{{"type", "connect_resp"}, {"ok", false},
                                          {"msg", "server not found"}}.dump(), from);
                    }
                }
            }

            // Prune stale entries about once a second.
            auto now = steady_clock::now();
            if (now - last_prune >= seconds(1)) {
                last_prune = now;
                for (auto it = servers.begin(); it != servers.end();) {
                    if (now - it->second.last_seen > kTtl) {
                        std::cout << "[mk-master] - " << it->second.info.name
                                  << " (timeout)\n";
                        it = servers.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "fatal: " << e.what() << "\n";
        mk::net_shutdown();
        return 1;
    }
}
