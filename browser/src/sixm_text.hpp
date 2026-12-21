#pragma once
// sixm_text.hpp - the text side of sixm.hpp, with nothing Windows-only in it.

#include <cctype>
#include <cstddef>
#include <string>

namespace mk {

// A SixM server's TLS key as its JOIN.txt shows it: "sha256/" and 32 bytes in base64. Returns the first one in the
// text, or empty. It also cleans what the server directory sends: anything that is not exactly a key is refused.
inline std::string FindSixmKey(const std::string& text) {
    const std::string prefix = "sha256/";
    for (std::size_t at = text.find(prefix); at != std::string::npos; at = text.find(prefix, at + 1)) {
        const std::size_t start = at + prefix.size();
        std::size_t end = start;
        while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '+' ||
                                     text[end] == '/' || text[end] == '-' || text[end] == '_')) ++end;
        if (end - start != 43) continue;
        if (end < text.size() && text[end] == '=') ++end;
        return text.substr(at, end - at);
    }
    return {};
}

inline bool IsSixmKey(const std::string& s) { return !s.empty() && FindSixmKey(s) == s; }

// SixM's rules for a server name: 1 to 64 characters, no quotes, backslashes, dollar signs or backticks.
inline std::string CleanSixmName(const std::string& name) {
    std::string out;
    for (char c : name)
        if (static_cast<unsigned char>(c) >= 0x20 && std::string("\"'\\$`").find(c) == std::string::npos) out += c;
    const auto first = out.find_first_not_of(" -");   // a leading - would read as an option
    if (first == std::string::npos) return "SixM server";
    out = out.substr(first, 64);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

} // namespace mk
