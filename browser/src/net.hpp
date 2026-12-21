#pragma once
#include <string>
#include <cstdint>
#include <stdexcept>

// ---------------------------------------------------------------------------
// Minimal cross-platform UDP socket wrapper (Winsock2 on Windows, BSD
// sockets elsewhere). Just enough for a directory server + a client.
// ---------------------------------------------------------------------------

#if defined(_WIN32)
  #define WIN32_LEAN_AND_MEAN
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #pragma comment(lib, "Ws2_32.lib")
  using socklen_t = int;
#else
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  using SOCKET = int;
  constexpr SOCKET INVALID_SOCKET = -1;
  constexpr int SOCKET_ERROR = -1;
#endif

namespace mk {

inline void net_init() {
#if defined(_WIN32)
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        throw std::runtime_error("WSAStartup failed");
#endif
}

inline void net_shutdown() {
#if defined(_WIN32)
    WSACleanup();
#endif
}

inline void close_socket(SOCKET s) {
#if defined(_WIN32)
    closesocket(s);
#else
    ::close(s);
#endif
}

struct Endpoint {
    sockaddr_in addr{};

    std::string ip() const {
        char buf[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &addr.sin_addr, buf, sizeof(buf));
        return buf;
    }
    std::uint16_t port() const { return ntohs(addr.sin_port); }
};

inline Endpoint make_endpoint(const std::string& ip, std::uint16_t port) {
    Endpoint ep;
    ep.addr.sin_family = AF_INET;
    ep.addr.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &ep.addr.sin_addr);
    return ep;
}

class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket() { if (sock_ != INVALID_SOCKET) close_socket(sock_); }
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    void open() {
        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) throw std::runtime_error("socket() failed");
    }

    // Server side: bind to listen. "0.0.0.0" = all interfaces.
    void bind(const std::string& ip, std::uint16_t port) {
        Endpoint ep = make_endpoint(ip, port);
        if (::bind(sock_, reinterpret_cast<sockaddr*>(&ep.addr), sizeof(ep.addr)) == SOCKET_ERROR)
            throw std::runtime_error("bind() failed");
    }

    // 0 = block forever. Lets a single-threaded loop wake up to do upkeep.
    void set_recv_timeout(int ms) {
#if defined(_WIN32)
        DWORD tv = static_cast<DWORD>(ms);
        setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
        timeval tv{};
        tv.tv_sec  = ms / 1000;
        tv.tv_usec = (ms % 1000) * 1000;
        setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
    }

    void send_to(const std::string& data, const Endpoint& to) {
        sendto(sock_, data.data(), static_cast<int>(data.size()), 0,
               reinterpret_cast<const sockaddr*>(&to.addr), sizeof(to.addr));
    }

    // false on timeout / no data; otherwise fills data + from.
    bool recv_from(std::string& data, Endpoint& from) {
        char buf[65536];   // a whole server list in one datagram
        socklen_t len = sizeof(from.addr);
        int n = recvfrom(sock_, buf, sizeof(buf), 0,
                         reinterpret_cast<sockaddr*>(&from.addr), &len);
        if (n <= 0) return false;
        data.assign(buf, static_cast<std::size_t>(n));
        return true;
    }

private:
    SOCKET sock_ = INVALID_SOCKET;
};

} // namespace mk
