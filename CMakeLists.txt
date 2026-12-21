cmake_minimum_required(VERSION 3.24)
project(mk_server LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Match the x64-windows-static triplet: link the CRT statically (/MT, /MTd).
# Requires CMP0091 = NEW, which is the default at this cmake_minimum_required.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# All three come from vcpkg (static triplet). nlohmann-json is header-only,
# so it is pulled via find_package rather than FetchContent now.
find_package(unofficial-sodium CONFIG REQUIRED)
find_package(minhook CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

add_library(mk_server SHARED mk_server.cpp mk_server.h)
target_compile_features(mk_server PRIVATE cxx_std_20)
set_target_properties(mk_server PROPERTIES PREFIX "" OUTPUT_NAME "mk_server")

target_link_libraries(mk_server PRIVATE
    unofficial-sodium::sodium
    minhook::minhook
    nlohmann_json::nlohmann_json
    ws2_32 d3d11 dxgi d3dcompiler)

if (MSVC)
    target_compile_options(mk_server PRIVATE /O2 /W4 /permissive-)
endif()
