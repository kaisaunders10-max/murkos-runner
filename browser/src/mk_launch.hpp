#pragma once
// mk_launch.hpp - launch an external game client from the server browser.
// Self-contained. #include from client_main.cpp and call mk::LaunchGame(...).

#include <windows.h>
#include <string>
#include <cstdint>
#include <filesystem>

namespace mk {
namespace detail {
    inline std::wstring Widen(const std::string& s) {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
        return w;
    }
    inline std::string Narrow(const std::wstring& w) {
        if (w.empty()) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
        std::string s(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
        return s;
    }
} // namespace detail

// Folder that the running .exe (mk_browser) lives in.
inline std::wstring ExeDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(std::wstring(buf, n)).parent_path().wstring();
}

// Pick the game exe: use the configured path (UTF-8) if set, else GTA6.exe next to the browser.
inline std::wstring ResolveGamePath(const std::string& configuredUtf8) {
    namespace fs = std::filesystem;
    if (!configuredUtf8.empty()) return detail::Widen(configuredUtf8);
    return (fs::path(ExeDir()) / L"GTA6.exe").wstring();
}

// Launch:  "<gameExe>" <joinFlag><ip>:<port>
//   e.g.   "C:\Game\GTA6.exe" -connect 1.2.3.4:30120
// Returns true on success; on failure returns false and fills 'err' (UTF-8) for the UI.
// joinFlag is a parameter because different games use different syntax (-connect, +connect, ...).
inline bool LaunchGame(const std::wstring& gameExe,
                       const std::string& ip, uint16_t port,
                       std::string& err,
                       const std::wstring& joinFlag = L"-connect ")
{
    namespace fs = std::filesystem;
    if (gameExe.empty() || !fs::exists(gameExe)) {
        err = "Game executable not found: " + detail::Narrow(gameExe);
        return false;
    }

    // First token must be the (quoted) exe; CreateProcessW needs a writable buffer.
    std::wstring cmd = L"\"" + gameExe + L"\" " + joinFlag +
                       detail::Widen(ip) + L":" + std::to_wstring(port);

    std::wstring workDir = fs::path(gameExe).parent_path().wstring();

    STARTUPINFOW si{}; si.cb = sizeof si;
    PROCESS_INFORMATION pi{};

    BOOL ok = CreateProcessW(
        gameExe.c_str(),   // explicit application path (avoids PATH / search surprises)
        cmd.data(),        // mutable command line
        nullptr, nullptr, FALSE,
        0, nullptr,
        workDir.c_str(),   // start in the game's own folder (most games expect their cwd here)
        &si, &pi);

    if (!ok) {
        err = "CreateProcess failed (WinError " + std::to_string(GetLastError()) + ").";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);   // fire-and-forget; we don't wait on the game
    return true;
}

} // namespace mk
