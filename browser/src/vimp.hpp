#pragma once
// vimp.hpp - VI:MP, multiplayer for GTA VI (https://github.com/VI-MP/VI-MP): find it on this PC, open it on a
// server (Connect) and run its dedicated server (Create Server). Nothing of VI:MP is included here.

#include "net.hpp"          // winsock2 before windows.h
#include "mk_launch.hpp"    // detail::Widen / Narrow
#include "vimp_cfg.hpp"

#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace mk {

struct VimpServerSettings {
    std::string   name;
    std::uint16_t port = 7788;
    int           max_players = 32;
    std::string   password;
    bool          open_to_network = false;   // false: only this PC can join
};

namespace detail {

inline std::wstring EnvVar(const wchar_t* name) {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    return (n == 0 || n >= std::size(buf)) ? std::wstring() : std::wstring(buf, n);
}

// One argument of a command line, quoted the way CommandLineToArgvW and the C runtime read it back.
inline std::wstring QuoteArg(const std::wstring& a) {
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

// Where VI:MP's own installer put it, or empty.
inline std::wstring VimpInstallerDir() {
    const wchar_t* key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{0767E210-0E9A-4B74-94F6-4F7BA823E0AA}_is1";
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
        for (DWORD view : {RRF_SUBKEY_WOW6464KEY, RRF_SUBKEY_WOW6432KEY}) {
            wchar_t buf[MAX_PATH * 2];
            DWORD bytes = sizeof buf;
            if (RegGetValueW(hive, key, L"InstallLocation", RRF_RT_REG_SZ | view, nullptr, buf, &bytes) == ERROR_SUCCESS && buf[0])
                return buf;
        }
    return {};
}

} // namespace detail

// The folder vimp.exe is in, or empty when VI:MP is not on this PC. A path the player typed (the folder or vimp.exe)
// comes first, then the copy Americas Launcher installs, then VI:MP's own installer.
inline std::filesystem::path FindVimpDir(const std::string& typed_utf8 = "") {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!typed_utf8.empty()) {
        fs::path p = detail::Widen(typed_utf8);
        if (fs::is_regular_file(p, ec)) p = p.parent_path();
        if (fs::is_regular_file(p / L"vimp.exe", ec)) return p;
    }
    if (const auto local = detail::EnvVar(L"LOCALAPPDATA"); !local.empty()) {
        const fs::path p = fs::path(local) / L"AmericasLauncher" / L"VI-MP";
        if (fs::is_regular_file(p / L"vimp.exe", ec)) return p;
    }
    if (const auto dir = detail::VimpInstallerDir(); !dir.empty())
        if (fs::is_regular_file(fs::path(dir) / L"vimp.exe", ec)) return dir;
    return {};
}

// Opens VI:MP on ip:port. VI:MP does the rest: its setup the first time, a locked server's password, the right
// version, and starting the game. The address comes from the server directory, so it is checked before it is used.
inline bool OpenInVimp(const std::filesystem::path& vimp_dir, const std::string& ip, std::uint16_t port, std::string& err) {
    in_addr parsed{};
    if (port == 0 || inet_pton(AF_INET, ip.c_str(), &parsed) != 1) {
        err = "That server has no valid address.";
        return false;
    }
    if (vimp_dir.empty()) {
        err = "VI:MP is not installed. In Americas Launcher open Mods and install VI:MP for your runner.";
        return false;
    }
    const std::wstring exe = (vimp_dir / L"vimp.exe").wstring();
    std::wstring cmd = detail::QuoteArg(exe) + L" " +
                       detail::QuoteArg(L"vimp://connect/" + detail::Widen(ip) + L":" + std::to_wstring(port));
    STARTUPINFOW si{}; si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, vimp_dir.c_str(), &si, &pi)) {
        err = "Could not start VI:MP (WinError " + std::to_string(GetLastError()) + ").";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// The VI:MP server this program runs. It has its own console window (type help there) and stops with this program.
class VimpHost {
public:
    VimpHost() = default;
    VimpHost(const VimpHost&) = delete;
    VimpHost& operator=(const VimpHost&) = delete;
    ~VimpHost() { stop(); }

    // %APPDATA%\murkos_runner\server: server.cfg, resources\ and the server's own data.
    static std::filesystem::path Folder() {
        const auto appdata = detail::EnvVar(L"APPDATA");
        return (appdata.empty() ? std::filesystem::temp_directory_path() : std::filesystem::path(appdata))
               / L"murkos_runner" / L"server";
    }

    bool running() const { return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT; }
    const VimpServerSettings& settings() const { return settings_; }

    bool start(const std::filesystem::path& vimp_dir, const VimpServerSettings& s, std::string& err) {
        namespace fs = std::filesystem;
        if (running()) { err = "Your server \"" + settings_.name + "\" is already running. Stop it first."; return false; }
        stop();
        if (vimp_dir.empty()) {
            err = "VI:MP is not installed. In Americas Launcher open Mods and install VI:MP for your runner.";
            return false;
        }
        const fs::path exe = vimp_dir / L"vimp-server.exe";
        std::error_code ec;
        if (!fs::is_regular_file(exe, ec)) { err = "vimp-server.exe is missing from " + detail::Narrow(vimp_dir.wstring()); return false; }

        const std::string ip = s.open_to_network ? "0.0.0.0" : "127.0.0.1";
        if (!PortFree(ip, s.port)) {
            err = "Port " + std::to_string(s.port) + " is already in use on this PC. Pick another port.";
            return false;
        }

        const fs::path folder = Folder();
        const fs::path cfg = folder / L"server.cfg";
        fs::create_directories(folder / L"resources", ec);
        if (ec) { err = "Could not create " + detail::Narrow(folder.wstring()) + ": " + ec.message(); return false; }
        // VI:MP's default resources. Files that are already there are kept, so your changes stay.
        const fs::path shipped = vimp_dir / L"server";
        if (fs::is_directory(shipped / L"resources", ec))
            fs::copy(shipped / L"resources", folder / L"resources", fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
        if (!fs::exists(cfg)) {
            std::ostringstream example;
            if (std::ifstream in(shipped / L"server.cfg", std::ios::binary); in) example << in.rdbuf();
            std::ofstream out(cfg, std::ios::binary | std::ios::trunc);
            out << ServerCfgFromExample(example.str());
            if (!out) { err = "Could not write " + detail::Narrow(cfg.wstring()); return false; }
        }

        std::wstring cmd = detail::QuoteArg(exe.wstring()) + L" --cfg " + detail::QuoteArg(cfg.wstring()) +
                           L" --bind " + detail::Widen(ip) + L":" + std::to_wstring(s.port) +
                           L" --max " + std::to_wstring(s.max_players) +
                           L" --name " + detail::QuoteArg(detail::Widen(s.name));
        if (!s.password.empty()) cmd += L" --password " + detail::QuoteArg(detail::Widen(s.password));

        // The job ends the server when this program ends, however it ends.
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limit, sizeof limit);

        STARTUPINFOW si{}; si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_SUSPENDED,
                            nullptr, folder.c_str(), &si, &pi)) {
            err = "Could not start vimp-server (WinError " + std::to_string(GetLastError()) + ").";
            stop();
            return false;
        }
        AssignProcessToJobObject(job_, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        process_ = pi.hProcess;
        settings_ = s;

        // A server that cannot start says so at once.
        if (WaitForSingleObject(process_, 700) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(process_, &code);
            err = "vimp-server closed straight away (code " + std::to_string(code) + "). Check " + detail::Narrow(cfg.wstring());
            stop();
            return false;
        }
        return true;
    }

    void stop() {
        if (job_) TerminateJobObject(job_, 0);
        if (process_) { WaitForSingleObject(process_, 2000); CloseHandle(process_); process_ = nullptr; }
        if (job_) { CloseHandle(job_); job_ = nullptr; }
    }

private:
    // The game uses UDP and the server's info uses TCP, both on the same number.
    static bool PortFree(const std::string& ip, std::uint16_t port) {
        net_init();
        bool ok = true;
        const Endpoint ep = make_endpoint(ip, port);
        for (int type : {SOCK_DGRAM, SOCK_STREAM}) {
            const SOCKET s = ::socket(AF_INET, type, 0);
            if (s == INVALID_SOCKET) { ok = false; break; }
            BOOL exclusive = TRUE;
            setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof exclusive);
            if (::bind(s, reinterpret_cast<const sockaddr*>(&ep.addr), sizeof ep.addr) == SOCKET_ERROR) ok = false;
            close_socket(s);
        }
        net_shutdown();
        return ok;
    }

    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    VimpServerSettings settings_;
};

} // namespace mk
