cmake_minimum_required(VERSION 3.22)
project(lanhub_core VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LANHUB_BUILD_TESTS "Build LanHub C++ Core unit tests" ON)

add_library(lanhub_core STATIC
    src/aead_transport.cpp
    src/crypto.cpp
    src/discovery.cpp
    src/engine.cpp
    src/lanhub_c_api.cpp
)

target_include_directories(lanhub_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(WIN32)
    target_link_libraries(lanhub_core PUBLIC ws2_32 bcrypt)
elseif(ANDROID)
    # Android bionic includes pthread in libc
else()
    find_package(Threads REQUIRED)
    target_link_libraries(lanhub_core PUBLIC Threads::Threads)
endif()

if(MSVC)
    target_compile_options(lanhub_core PRIVATE /W4)
else()
    target_compile_options(lanhub_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(LANHUB_BUILD_TESTS AND NOT ANDROID)
    enable_testing()
    add_executable(lanhub_tests tests/test_core.cpp)
    target_include_directories(lanhub_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(lanhub_tests PRIVATE lanhub_core)
    add_test(NAME lanhub_tests COMMAND lanhub_tests)
endif()
