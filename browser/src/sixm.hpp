#pragma once
// sixm.hpp - SixM, GTA VI multiplayer (https://sixm.win): find it on this PC, open it (Connect) and run its dedicated
// server (Create Server). Nothing of SixM is included here, and this program is not made by SixM.
//
// SixM has no link or option that opens it on a community server: its SixM.exe only takes a link to the official one.
// So Connect opens SixM and shows the address, port and TLS key to paste into Saved Servers > Direct connect.

#include "net.hpp"          // winsock2 before windows.h
#include "mk_launch.hpp"    // detail::Widen / Narrow
#include "sixm_text.hpp"

#include <windows.h>
#include <iphlpapi.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "advapi32.lib")

namespace mk {

namespace detail {

inline std::wstring EnvVar(const wchar_t* name) {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return (n == 0 || n >= std::size(buf)) ? std::wstring() : std::wstring(buf, n);
}

// Is a program on this PC listening on this TCP port?
inline bool TcpListening(std::uint16_t port) {
    std::vector<unsigned char> buf(64 * 1024);
    ULONG size = static_cast<ULONG>(buf.size());
    DWORD r = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_BASIC_LISTENER, 0);
    if (r == ERROR_INSUFFICIENT_BUFFER) {
        buf.resize(size + 4096);
        size = static_cast<ULONG>(buf.size());
        r = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_BASIC_LISTENER, 0);
    }
    if (r != NO_ERROR) return false;
    const auto* table = reinterpret_cast<const MIB_TCPTABLE*>(buf.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i)
        if (ntohs(static_cast<u_short>(table->table[i].dwLocalPort)) == port) return true;
    return false;
}

} // namespace detail

// The folder SixM.exe is in, or empty when SixM is not installed.
inline std::filesystem::path FindSixmDir() {
    namespace fs = std::filesystem;
    std::error_code ec;
    wchar_t buf[MAX_PATH * 2];
    DWORD bytes = sizeof buf;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\SixM Launcher",
                     L"InstallLocation", RRF_RT_REG_SZ, nullptr, buf, &bytes) == ERROR_SUCCESS)
        if (const fs::path p = buf; fs::is_regular_file(p / L"SixM.exe", ec)) return p;
    if (const auto local = detail::EnvVar(L"LOCALAPPDATA"); !local.empty())
        if (const fs::path p = fs::path(local) / L"Programs" / L"SixM Launcher"; fs::is_regular_file(p / L"SixM.exe", ec)) return p;
    return {};
}

inline bool OpenSixm(const std::filesystem::path& sixm_dir, std::string& err) {
    if (sixm_dir.empty()) { err = "SixM is not installed. Get it from sixm.win/download."; return false; }
    const std::wstring exe = (sixm_dir / L"SixM.exe").wstring();
    std::wstring cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, sixm_dir.c_str(), &si, &pi)) {
        err = "Could not start SixM (WinError " + std::to_string(GetLastError()) + ").";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// The extracted SixM server (the folder with start.ps1): the folder typed, or a sixm-server-... folder in it. With
// nothing typed, C:\SixM, the folder SixM's guide uses. Empty when it is not there.
inline std::filesystem::path FindSixmServerDir(const std::string& typed_utf8) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = typed_utf8.empty() ? fs::path(L"C:\\SixM") : fs::path(detail::Widen(typed_utf8));
    if (fs::is_regular_file(root / L"start.ps1", ec)) return root;
    fs::path best;
    fs::file_time_type newest{};
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->path().filename().wstring().rfind(L"sixm-server-", 0) != 0) continue;
        const auto script = it->path() / L"start.ps1";
        if (!fs::is_regular_file(script, e2)) continue;
        const auto t = fs::last_write_time(script, e2);
        if (best.empty() || t > newest) { best = it->path(); newest = t; }
    }
    return best;
}

// The SixM server started from here. It runs in its own window and keeps running when this program closes, because
// SixM saves its world when it is stopped with Ctrl+C in that window.
class SixmHost {
public:
    SixmHost() = default;
    SixmHost(const SixmHost&) = delete;
    SixmHost& operator=(const SixmHost&) = delete;
    ~SixmHost() { if (process_) CloseHandle(process_); }

    const std::string& name() const { return name_; }
    std::uint16_t port() const { return port_; }
    bool running() const { return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT; }

    bool start(const std::filesystem::path& server_dir, const std::string& name, std::uint16_t port, int max_players, std::string& err) {
        if (running()) { err = "Your server \"" + name_ + "\" is already running. Press Ctrl+C in its window first."; return false; }
        if (process_) { CloseHandle(process_); process_ = nullptr; }
        if (server_dir.empty()) {
            err = "The SixM server was not found. Download it from sixm.win/developers/downloads, extract it into C:\\SixM, "
                  "or type its folder below.";
            return false;
        }
        if (detail::TcpListening(port)) {
            err = "Port " + std::to_string(port) + " is already in use on this PC. Pick another port.";
            return false;
        }
        name_ = CleanSixmName(name);
        port_ = port;
        dir_  = server_dir;

        // As in SixM's Windows hosting guide: start.ps1 -Name ... -MaxPlayers ... -Port ...
        const std::wstring shell = detail::EnvVar(L"SystemRoot") + L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
        std::wstring cmd = L"\"" + shell + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" + (server_dir / L"start.ps1").wstring() +
                           L"\" -Name \"" + detail::Widen(name_) + L"\" -MaxPlayers " + std::to_wstring(max_players) +
                           L" -Port " + std::to_wstring(port);
        STARTUPINFOW si{}; si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(shell.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, server_dir.c_str(), &si, &pi)) {
            err = "Could not start the SixM server (WinError " + std::to_string(GetLastError()) + ").";
            return false;
        }
        CloseHandle(pi.hThread);
        process_ = pi.hProcess;
        return true;
    }

    // The server's TLS key once players can reach it, empty until then. The key is in sixm-data\JOIN.txt, beside the
    // server's folder or in it.
    std::string ready_key() const {
        if (!running() || !detail::TcpListening(port_)) return {};
        for (const auto& base : {dir_.parent_path(), dir_}) {
            std::ifstream in(base / L"sixm-data" / L"JOIN.txt", std::ios::binary);
            if (!in) continue;
            std::ostringstream text;
            text << in.rdbuf();
            if (auto key = FindSixmKey(text.str()); !key.empty()) return key;
        }
        return {};
    }

private:
    HANDLE process_ = nullptr;
    std::string name_;
    std::uint16_t port_ = 0;
    std::filesystem::path dir_;
};

} // namespace mk
