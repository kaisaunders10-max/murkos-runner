# MK Server Browser (standalone)

A self-contained client/server pair:

- **`mk_master`** — a console UDP directory server. Owns the
  handshake/heartbeat protocol and keeps an in-memory list of registered
  servers. Runs anywhere (localhost or a VPS). Windows + Linux.
- **`mk_browser`** — a Dear ImGui + DirectX 11 desktop app that lists servers,
  runs a [VI:MP](https://github.com/VI-MP/VI-MP) server on this PC (Create
  Server) and opens VI:MP on the selected server (Connect). Windows only (DX11).

VI:MP is GTA VI multiplayer, made by other people and not included here.
Install it first: Americas Launcher > Mods > VI:MP.

Nothing here injects into, hooks, or reads another process. The client's
keyboard input is handled entirely by ImGui's own `InputText`; the network is
plain JSON over UDP.

## Files

```
CMakeLists.txt        two targets: mk_master, mk_browser
vcpkg.json            deps: nlohmann-json, imgui[dx11-binding,win32-binding]
src/protocol.hpp      shared message schema (ServerInfo + JSON)
src/net.hpp           cross-platform UDP socket wrapper
src/server_main.cpp   mk_master
src/net_client.hpp    background-threaded UDP client used by the UI
src/client_main.cpp   mk_browser (window + DX11 + ImGui + UI)
src/vimp.hpp          finds VI:MP, opens it on a server, runs vimp-server
src/vimp_cfg.hpp      the first server.cfg for a new server
```

## Build (Windows, static linking)

```
cmake -B build -S . ^
  -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%/scripts/buildsystems/vcpkg.cmake ^
  -DVCPKG_TARGET_TRIPLET=x64-windows-static
cmake --build build --config Release
```

## Build the server on Linux (e.g. a VPS)

```
cmake -B build -S . -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake
cmake --build build --target mk_master
```

## Run

```
mk_master 30100          # start the directory on udp/30100
mk_browser               # start the UI (reads mk_browser_config.json)
```

Point the client at the directory by editing `master_ip` / `master_port` in
`mk_browser_config.json` (written next to the exe by "Save path").

## Your VI:MP server

Create Server keeps it in `%APPDATA%\murkos_runner\server`: `server.cfg` (yours
to edit), `resources\` and its data. It stops when mk_browser closes. For other
people to join, tick "Let other people join" and open the port for UDP and TCP.

## Protocol (one JSON object per datagram)

| type           | dir | fields                                    |
|----------------|-----|-------------------------------------------|
| `hello`        | C→S | `client`, `ver`                           |
| `hello_ack`    | S→C | `session`, `ver`                          |
| `register`     | C→S | `session`, `name`, `map`, `port`, `max_players` |
| `register_ack` | S→C | `server_id`, `port`                       |
| `heartbeat`    | C→S | `session`, (`server_id`, `players`)       |
| `list`         | C→S | `session`                                 |
| `list_resp`    | S→C | `servers[]`                               |
| `connect`      | C→S | `session`, `server_id`                    |
| `connect_resp` | S→C | `ok`, `ip`, `port` / `msg`                |

## Optional hardening (later)

If you want the directory traffic authenticated/encrypted, wrap each datagram
in a libsodium `crypto_box` (or `crypto_secretbox` with a shared key) — that's
a clean security layer, not an obfuscation trick. Happy to wire it in.
