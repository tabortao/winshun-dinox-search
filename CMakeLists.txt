cmake_minimum_required(VERSION 3.20)
project(tabortao_dinox_search VERSION 0.2.0 LANGUAGES CXX RC)

set(PROJECT_AUTHOR "tabortao")
set(PROJECT_HOMEPAGE "https://github.com/tabortao/winshun-dinox-search")
set(CMAKE_PROJECT_HOMEPAGE_URL "${PROJECT_HOMEPAGE}")

# The plugin is a plain C++17 Windows x64 console program. It speaks the
# Win顺 resident protocol (JSON-RPC 2.0, one line per message, UTF-8) on
# stdin/stdout; third_party/winshun.h is the official SDK and needs nothing
# but Win32 and the standard library. The Dinox CLI itself is a Node script
# that this plugin runs with node.exe, so the exe has no other dependency and
# runs on a bare machine.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT MSVC)
    message(FATAL_ERROR "Build with MSVC (Visual Studio 2022 / Build Tools, x64).")
endif()

# Static CRT: the plugin folder then needs no VC++ redistributable at all.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_options(/utf-8 /W4 /permissive- /EHsc /MP)
add_link_options(/DYNAMICBASE /NXCOMPAT)

set(OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${OUTPUT_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OUTPUT_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${OUTPUT_DIR}")

add_library(dinox_core STATIC src/dinox.cpp)
target_include_directories(dinox_core PUBLIC src third_party)
target_link_libraries(dinox_core PUBLIC advapi32)

add_executable(dinox-search src/main.cpp src/version.rc)
target_link_libraries(dinox-search PRIVATE dinox_core)

# protocol-test drives the exe over the same pipes Win顺 uses.
add_executable(protocol-test tools/protocol-test.cpp)
target_link_libraries(protocol-test PRIVATE dinox_core)

# stub-app stands in for Dinox.exe in the tests: it writes the note URL it was
# started with next to itself, so "Enter opens the app" can be checked offline.
add_executable(stub-app tools/stub-app.cpp)

# Build lands both in bin/ and, for the plugin, next to its plugin.json.
add_custom_command(TARGET dinox-search POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:dinox-search>"
            "${CMAKE_SOURCE_DIR}/tabortao.dinox-search/dinox-search.exe"
    COMMENT "Copying dinox-search.exe into the plugin folder")