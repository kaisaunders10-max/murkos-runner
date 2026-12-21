cmake_minimum_required(VERSION 3.20)
project(mk_server_browser CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Keep static linking: build with the static triplet
#   -DVCPKG_TARGET_TRIPLET=x64-windows-static
# and statically link the MSVC runtime.
if (MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/W4 /permissive-)
endif()

find_package(nlohmann_json CONFIG REQUIRED)

# --- standalone directory / heartbeat server (Windows or Linux) ---
add_executable(mk_master src/server_main.cpp)
target_include_directories(mk_master PRIVATE src)
target_link_libraries(mk_master PRIVATE nlohmann_json::nlohmann_json)
if (WIN32)
    target_link_libraries(mk_master PRIVATE ws2_32)
endif()

# --- ImGui / DX11 client (Windows only) ---
if (WIN32)
    find_package(imgui CONFIG REQUIRED)
    add_executable(mk_browser src/client_main.cpp src/mk_create_server_modal.cpp)
    target_include_directories(mk_browser PRIVATE src)
    target_compile_definitions(mk_browser PRIVATE UNICODE _UNICODE)
    target_link_libraries(mk_browser PRIVATE
        nlohmann_json::nlohmann_json
        imgui::imgui
        d3d11 dxgi ws2_32)
endif()
