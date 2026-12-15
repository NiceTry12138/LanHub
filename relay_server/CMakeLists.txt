cmake_minimum_required(VERSION 3.20)
project(lanhub_relay VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_executable(lanhub_relay
    main.cpp
    "${CMAKE_CURRENT_SOURCE_DIR}/../cpp_core/src/crypto.cpp"
)

target_include_directories(lanhub_relay PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../cpp_core/src"
)

target_link_libraries(lanhub_relay PRIVATE Threads::Threads)
target_compile_options(lanhub_relay PRIVATE -Wall -Wextra -Wpedantic)
