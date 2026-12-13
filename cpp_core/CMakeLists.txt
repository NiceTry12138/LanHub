cmake_minimum_required(VERSION 3.22)
project(lanhub_core VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LANHUB_BUILD_TESTS "Build LanHub C++ Core unit tests" ON)
option(LANHUB_BUILD_SHARED "Build lanhub_core as a shared library (DLL/so/dylib)" OFF)

if(LANHUB_BUILD_SHARED)
    set(LANHUB_LIB_TYPE SHARED)
else()
    set(LANHUB_LIB_TYPE STATIC)
endif()

add_library(lanhub_core ${LANHUB_LIB_TYPE}
    src/aead_transport.cpp
    src/crypto.cpp
    src/discovery.cpp
    src/engine.cpp
    src/lanhub_c_api.cpp
)

if(LANHUB_BUILD_SHARED)
    target_compile_definitions(lanhub_core PUBLIC LANHUB_SHARED PRIVATE LANHUB_EXPORTS)
endif()

target_include_directories(lanhub_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(WIN32)
    target_compile_definitions(lanhub_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(lanhub_core PUBLIC ws2_32 bcrypt)
elseif(ANDROID OR OHOS)
    # Android bionic and OpenHarmony musl include pthread in libc
else()
    find_package(Threads REQUIRED)
    target_link_libraries(lanhub_core PUBLIC Threads::Threads)
endif()

if(MSVC)
    target_compile_options(lanhub_core PRIVATE /W4)
else()
    target_compile_options(lanhub_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(LANHUB_BUILD_TESTS AND NOT ANDROID AND NOT OHOS)
    enable_testing()
    add_executable(lanhub_tests tests/test_core.cpp)
    target_include_directories(lanhub_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(lanhub_tests PRIVATE lanhub_core)
    add_test(NAME lanhub_tests COMMAND lanhub_tests)
endif()
