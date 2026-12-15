cmake_minimum_required(VERSION 3.22)
project(lanhub_linux VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LANHUB_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(
    "${CMAKE_CURRENT_SOURCE_DIR}/../../cpp_core"
    "${CMAKE_CURRENT_BINARY_DIR}/cpp_core_build"
)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11 xtst)

add_executable(lanhub
    src/main.cpp
)

target_include_directories(lanhub PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../cpp_core/src" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(lanhub PRIVATE lanhub_core PkgConfig::GTK3 PkgConfig::X11)
target_compile_options(lanhub PRIVATE -Wall -Wextra)
