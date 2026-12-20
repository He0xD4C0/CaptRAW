# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 CaptRAW Contributors
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(captraw_rpc VERSION 0.1.0 LANGUAGES CXX)
    include(CTest)
endif()

if(NOT TARGET captraw_protocol)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../protocol"
        "${CMAKE_CURRENT_BINARY_DIR}/protocol")
endif()

# v2 JSON Lines codec and shape validation. Pure in-memory C++17; the only
# third-party code is the vendored nlohmann/json single header under
# third_party/nlohmann (MIT, see VERSION.md and LICENSE.MIT).
add_library(captraw_rpc STATIC
    src/json_codec.cpp
    src/jsonl_transport.cpp
    src/terminal_codec.cpp
    src/terminal_bridge.cpp
    src/core_control_plane.cpp
    src/core_jsonl_connection.cpp
    src/core_dispatcher.cpp
)
add_library(captraw::rpc ALIAS captraw_rpc)
target_link_libraries(captraw_rpc PUBLIC captraw_protocol)
target_include_directories(captraw_rpc PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_include_directories(captraw_rpc SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party>"
)
target_compile_features(captraw_rpc PUBLIC cxx_std_17)
set_target_properties(captraw_rpc PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

if(MSVC)
    set(CAPTRAW_RPC_WARNINGS /W4 /permissive- /utf-8)
else()
    set(CAPTRAW_RPC_WARNINGS -Wall -Wextra -Wpedantic)
endif()
target_compile_options(captraw_rpc PRIVATE ${CAPTRAW_RPC_WARNINGS})

if(BUILD_TESTING)
    add_executable(captraw_rpc_json_codec_test
        tests/json_codec_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_json_codec_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_json_codec_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_json_codec_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_json_codec COMMAND captraw_rpc_json_codec_test)

    add_executable(captraw_rpc_core_dispatcher_test
        tests/core_dispatcher_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_core_dispatcher_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_core_dispatcher_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_core_dispatcher_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_core_dispatcher COMMAND captraw_rpc_core_dispatcher_test)

    add_executable(captraw_rpc_json_hardening_test
        tests/json_codec_hardening_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_json_hardening_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_json_hardening_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_json_hardening_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_json_hardening COMMAND captraw_rpc_json_hardening_test)

    add_executable(captraw_rpc_terminal_codec_test
        tests/terminal_codec_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_terminal_codec_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_terminal_codec_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_terminal_codec_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_terminal_codec COMMAND captraw_rpc_terminal_codec_test)

    add_executable(captraw_rpc_terminal_bridge_test
        tests/terminal_bridge_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_terminal_bridge_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_terminal_bridge_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_terminal_bridge_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_terminal_bridge COMMAND captraw_rpc_terminal_bridge_test)

    add_executable(captraw_rpc_core_control_plane_test
        tests/core_control_plane_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_core_control_plane_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_core_control_plane_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_core_control_plane_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_core_control_plane COMMAND captraw_rpc_core_control_plane_test)

    add_executable(captraw_rpc_scheduler_wiring_test
        tests/scheduler_wiring_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_scheduler_wiring_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_scheduler_wiring_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_scheduler_wiring_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_scheduler_wiring COMMAND captraw_rpc_scheduler_wiring_test)

    add_executable(captraw_rpc_job_terminal_test
        tests/job_terminal_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_job_terminal_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_job_terminal_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_job_terminal_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_job_terminal COMMAND captraw_rpc_job_terminal_test)

    add_executable(captraw_rpc_jsonl_transport_test
        tests/jsonl_transport_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_jsonl_transport_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_jsonl_transport_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_jsonl_transport_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_jsonl_transport COMMAND captraw_rpc_jsonl_transport_test)

    add_executable(captraw_rpc_render_event_test
        tests/render_event_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_render_event_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_render_event_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_render_event_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_render_event COMMAND captraw_rpc_render_event_test)

    add_executable(captraw_rpc_core_jsonl_connection_test
        tests/core_jsonl_connection_test.cpp
        tests/test_support.hpp
    )
    target_link_libraries(captraw_rpc_core_jsonl_connection_test PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_core_jsonl_connection_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_core_jsonl_connection_test PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(NAME captraw_rpc_core_jsonl_connection COMMAND captraw_rpc_core_jsonl_connection_test)

    add_executable(captraw_rpc_stdio_probe tools/core_stdio_probe.cpp)
    target_link_libraries(captraw_rpc_stdio_probe PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_stdio_probe PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_stdio_probe PRIVATE ${CAPTRAW_RPC_WARNINGS})
    add_test(
        NAME captraw_rpc_stdio_probe
        COMMAND "${CMAKE_COMMAND}"
            "-DPROBE=$<TARGET_FILE:captraw_rpc_stdio_probe>"
            "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/tests/data/stdio_probe_input.jsonl"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/stdio_probe_check.cmake"
    )
    add_test(
        NAME captraw_rpc_stdio_probe_supersede
        COMMAND "${CMAKE_COMMAND}"
            "-DPROBE=$<TARGET_FILE:captraw_rpc_stdio_probe>"
            "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/tests/data/stdio_probe_supersede_input.jsonl"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/stdio_probe_supersede_check.cmake"
    )
    add_test(
        NAME captraw_rpc_stdio_probe_fail
        COMMAND "${CMAKE_COMMAND}"
            "-DPROBE=$<TARGET_FILE:captraw_rpc_stdio_probe>"
            "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/tests/data/stdio_probe_supersede_input.jsonl"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/stdio_probe_fail_check.cmake"
    )
    add_test(
        NAME captraw_rpc_stdio_probe_terminal
        COMMAND "${CMAKE_COMMAND}"
            "-DPROBE=$<TARGET_FILE:captraw_rpc_stdio_probe>"
            "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/tests/data/stdio_probe_supersede_input.jsonl"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/stdio_probe_terminal_check.cmake"
    )
    add_test(
        NAME captraw_rpc_stdio_probe_terminal_ack
        COMMAND "${CMAKE_COMMAND}"
            "-DPROBE=$<TARGET_FILE:captraw_rpc_stdio_probe>"
            "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/tests/data/stdio_probe_terminal_ack_input.jsonl"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/stdio_probe_terminal_ack_check.cmake"
    )

    # Diagnostic host (not a renderer / not product Core): publishes synthetic
    # terminal leases through CoreControlPlane and writes sidecar lease files
    # for Shell-side end-to-end transport tests.
    add_executable(captraw_rpc_terminal_probe tools/core_terminal_probe.cpp)
    target_link_libraries(captraw_rpc_terminal_probe PRIVATE captraw_rpc)
    set_target_properties(captraw_rpc_terminal_probe PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_rpc_terminal_probe PRIVATE ${CAPTRAW_RPC_WARNINGS})
endif()
