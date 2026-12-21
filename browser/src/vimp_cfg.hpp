#pragma once
// vimp_cfg.hpp - the text side of vimp.hpp, with nothing Windows-only in it.

#include <cctype>
#include <sstream>
#include <string>

namespace mk {

// The first server.cfg for a server made with Create Server: VI:MP's own example without its comments and without
// what the runner passes on the command line (address, name, max players, password). Written once, then it is yours
// to edit: admins, extra resources, spawn point...
inline std::string ServerCfgFromExample(const std::string& example) {
    std::string out =
        "# Your VI:MP server. Edit this file as you like: Murkos Runner only writes it when it is missing.\n"
        "# Name, port, max players and password come from the Create Server window and win over this file.\n"
        "# Put your own resources in the resources folder beside this file and add an ensure line for each.\n\n";
    bool any_ensure = false;
    std::istringstream in(example);
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        const auto start = line.find_first_not_of(" \t");
        if (start == std::string::npos || line[start] == '#' || line.compare(start, 2, "//") == 0) continue;
        line.erase(0, start);
        bool ours = false;
        for (const char* key : {"endpoint_add_", "sv_hostname", "sv_maxclients", "sv_password"})
            ours = ours || line.find(key) != std::string::npos;
        if (ours) continue;
        any_ensure = any_ensure || line.rfind("ensure ", 0) == 0;
        out += line + "\n";
    }
    if (!any_ensure)   // no example to read: what a server needs to let players spawn, talk and see each other
        for (const char* r : {"sessionmanager", "spawnmanager", "basic-gamemode", "hardcap", "chat", "playerlist",
                              "playernames", "playerblips", "voice", "pvp", "admin"})
            out += std::string("ensure ") + r + "\n";
    return out;
}

} // namespace mk
