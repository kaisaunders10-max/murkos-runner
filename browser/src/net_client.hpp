#pragma once
#include "protocol.hpp"
#include "net.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// ---------------------------------------------------------------------------
// NetClient: owns the UDP socket on a background thread, performs the
// handshake, sends periodic heartbeats + list refreshes, and exposes a
// thread-safe snapshot to the UI thread. The UI pushes commands
// (refresh / register / connect); it never blocks on the network.
// ---------------------------------------------------------------------------

namespace mk {

class NetClient {
public:
    void start(const std::string& master_ip, std::uint16_t master_port) {
        master_ = make_endpoint(master_ip, master_port);
        running_ = true;
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        running_ = false;
        if (thread_.joinable()) thread_.join();
    }

    ~NetClient() { stop(); }

    // ---- called from the UI thread ----
    std::vector<ServerInfo> servers() {
        std::lock_guard<std::mutex> lk(mtx_);
        return servers_;
    }
    bool connected() const { return session_ready_; }
    std::string status() {
        std::lock_guard<std::mutex> lk(mtx_);
        return status_;
    }
    std::string last_connect_target() {
        std::lock_guard<std::mutex> lk(mtx_);
        return connect_target_;
    }

    void request_refresh() { push({CmdType::List, {}, ""}); }
    void request_register(const ServerInfo& s) { push({CmdType::Register, s, ""}); }
    void request_connect(const std::string& id) { push({CmdType::Connect, {}, id}); }
    // Stop keeping the server on this port alive: mk_master takes it off the list within 30 s.
    void request_forget(std::uint16_t port) { ServerInfo s; s.port = port; push({CmdType::Forget, s, ""}); }

private:
    enum class CmdType { List, Register, Connect, Forget };
    struct Command {
        CmdType type;
        ServerInfo server;      // for Register, Forget (its port)
        std::string server_id;  // for Connect
    };

    void push(Command c) {
        std::lock_guard<std::mutex> lk(cmd_mtx_);
        cmds_.push_back(std::move(c));
    }
    void set_status(const std::string& s) {
        std::lock_guard<std::mutex> lk(mtx_);
        status_ = s;
    }
    void send(const json& j) { sock_.send_to(j.dump(), master_); }

    void run() {
        using namespace std::chrono;
        try {
            net_init();
            sock_.open();
            sock_.set_recv_timeout(200);   // 5 Hz: pump commands + upkeep

            send(json{{"type", "hello"}, {"client", "mk_browser"},
                      {"ver", kProtocolVersion}});
            set_status("connecting to master...");

            auto last_hb   = steady_clock::now();
            auto last_list = steady_clock::now() - seconds(10);

            while (running_) {
                drain_commands();

                auto now = steady_clock::now();
                if (session_ready_ && now - last_hb >= seconds(5)) {
                    last_hb = now;
                    if (my_servers_.empty())
                        send(json{{"type", "heartbeat"}, {"session", session_}});
                    // mk_master drops a server after 30 s without a heartbeat that names it.
                    for (const auto& s : my_servers_)
                        send(json{{"type", "heartbeat"}, {"session", session_},
                                  {"server_id", s.id}});
                }
                if (session_ready_ && now - last_list >= seconds(3)) {
                    last_list = now;
                    send(json{{"type", "list"}, {"session", session_}});
                }

                std::string raw;
                Endpoint from;
                if (sock_.recv_from(raw, from)) handle(raw);
            }
        } catch (const std::exception& e) {
            set_status(std::string("net error: ") + e.what());
        }
        net_shutdown();
    }

    void drain_commands() {
        std::deque<Command> local;
        {
            std::lock_guard<std::mutex> lk(cmd_mtx_);
            local.swap(cmds_);
        }
        for (auto& c : local) {
            switch (c.type) {
            case CmdType::List:
                send(json{{"type", "list"}, {"session", session_}});
                break;
            case CmdType::Register:
                send(json{{"type", "register"}, {"session", session_},
                          {"name", c.server.name}, {"map", c.server.map},
                          {"port", c.server.port}, {"max_players", c.server.max_players},
                          {"key", c.server.key}});
                break;
            case CmdType::Connect:
                send(json{{"type", "connect"}, {"session", session_},
                          {"server_id", c.server_id}});
                break;
            case CmdType::Forget:   // port 0: an older mk_master, which does not say which server it was
                std::erase_if(my_servers_, [&](const ServerInfo& s) { return s.port == c.server.port || s.port == 0; });
                break;
            }
        }
    }

    void handle(const std::string& raw) {
        json msg;
        try { msg = json::parse(raw); }
        catch (...) { return; }

        const std::string type = msg.value("type", "");

        if (type == "hello_ack") {
            session_ = msg.value("session", "");
            session_ready_ = true;
            set_status("connected");
        }
        else if (type == "list_resp") {
            std::vector<ServerInfo> next;
            for (auto& j : msg.value("servers", json::array()))
                next.push_back(ServerInfo::from_json(j));
            std::lock_guard<std::mutex> lk(mtx_);
            servers_ = std::move(next);
        }
        else if (type == "register_ack") {
            ServerInfo s;
            s.id   = msg.value("server_id", "");
            s.port = static_cast<std::uint16_t>(msg.value("port", 0));
            if (!s.id.empty()) my_servers_.push_back(s);
            set_status("server created: " + s.id);
        }
        else if (type == "connect_resp") {
            std::lock_guard<std::mutex> lk(mtx_);
            if (msg.value("ok", false))
                connect_target_ = msg.value("ip", "") + ":" +
                                  std::to_string(msg.value("port", 0));
            else
                status_ = "connect failed: " + msg.value("msg", "");
        }
    }

    UdpSocket sock_;
    Endpoint  master_{};
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> session_ready_{false};
    std::string session_;                 // net thread only
    std::vector<ServerInfo> my_servers_;  // id and port of what this browser created; net thread only

    std::mutex mtx_;
    std::vector<ServerInfo> servers_;
    std::string status_ = "idle";
    std::string connect_target_;

    std::mutex cmd_mtx_;
    std::deque<Command> cmds_;
};

} // namespace mk
