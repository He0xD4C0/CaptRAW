# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 CaptRAW Contributors
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(captraw_protocol VERSION 0.1.0 LANGUAGES CXX)
    include(CTest)
endif()

# Pure C++17, standard library only: v2 control-plane state prototypes.
add_library(captraw_protocol
    src/stream_watermarks.cpp
    src/lease_table.cpp
    src/intent_coordinator.cpp
    src/job_scheduler.cpp
)
add_library(captraw::protocol ALIAS captraw_protocol)

target_include_directories(captraw_protocol PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_protocol PUBLIC cxx_std_17)
set_target_properties(captraw_protocol PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

if(MSVC)
    set(CAPTRAW_PROTOCOL_WARNINGS /W4 /permissive-)
else()
    set(CAPTRAW_PROTOCOL_WARNINGS -Wall -Wextra -Wpedantic)
endif()
target_compile_options(captraw_protocol PRIVATE ${CAPTRAW_PROTOCOL_WARNINGS})

if(BUILD_TESTING)
    foreach(protocol_test IN ITEMS stream_watermarks lease_table intent_coordinator job_scheduler)
        set(protocol_test_target "captraw_protocol_${protocol_test}_test")
        add_executable(${protocol_test_target}
            "tests/${protocol_test}_test.cpp"
            tests/test_support.hpp
        )
        target_link_libraries(${protocol_test_target} PRIVATE captraw_protocol)
        set_target_properties(${protocol_test_target} PROPERTIES
            CXX_STANDARD 17
            CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS OFF
        )
        target_compile_options(${protocol_test_target}
            PRIVATE ${CAPTRAW_PROTOCOL_WARNINGS})
        add_test(NAME "captraw_protocol_${protocol_test}"
            COMMAND ${protocol_test_target})
    endforeach()
endif()
