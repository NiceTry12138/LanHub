cmake_minimum_required(VERSION 3.22)
project(lanhub_napi LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LANHUB_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../cpp_core"
    "${CMAKE_CURRENT_BINARY_DIR}/cpp_core_build"
)

add_library(lanhub_napi SHARED
    lanhub_napi.cpp
)

target_link_libraries(lanhub_napi
    PRIVATE
        lanhub_core
        libace_napi.z.so
)
