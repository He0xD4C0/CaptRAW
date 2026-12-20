# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 CaptRAW Contributors
cmake_minimum_required(VERSION 3.20)
project(captraw_core VERSION 0.1.0 LANGUAGES CXX)

include(CTest)

# Standalone Core memory prototype: no third-party dependencies, no ART,
# no dependency on lib/, native/, Shell packages or build scripts.
add_library(captraw_core_memory STATIC
    memory/buffer_store.cpp
    memory/resource_budget.cpp
)
add_library(captraw::core_memory ALIAS captraw_core_memory)
target_include_directories(captraw_core_memory PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/memory>"
)
target_compile_features(captraw_core_memory PUBLIC cxx_std_17)
set_target_properties(captraw_core_memory PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

if(MSVC)
    set(CAPTRAW_CORE_MEMORY_WARNINGS /W4 /permissive- /utf-8)
else()
    set(CAPTRAW_CORE_MEMORY_WARNINGS -Wall -Wextra -Wpedantic)
endif()
target_compile_options(captraw_core_memory PRIVATE ${CAPTRAW_CORE_MEMORY_WARNINGS})

# Real OS physical-memory probe + explicit budget planning CLI (Windows/Linux;
# other platforms report unsupported at runtime). No GPU/RSS auto-discovery.
add_executable(captraw_resource_probe tools/resource_probe.cpp)
target_link_libraries(captraw_resource_probe PRIVATE captraw_core_memory)
set_target_properties(captraw_resource_probe PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(captraw_resource_probe PRIVATE ${CAPTRAW_CORE_MEMORY_WARNINGS})
if(WIN32)
    target_link_libraries(captraw_resource_probe PRIVATE psapi dxgi)
endif()

if(BUILD_TESTING)
    add_executable(captraw_core_memory_smoke tests/buffer_store_smoke.cpp)
    target_link_libraries(captraw_core_memory_smoke PRIVATE captraw_core_memory)
    set_target_properties(captraw_core_memory_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_core_memory_smoke PRIVATE ${CAPTRAW_CORE_MEMORY_WARNINGS})
    add_test(NAME captraw_core_memory_smoke COMMAND captraw_core_memory_smoke)

    add_executable(captraw_resource_budget_smoke tests/resource_budget_smoke.cpp)
    target_link_libraries(captraw_resource_budget_smoke PRIVATE captraw_core_memory)
    set_target_properties(captraw_resource_budget_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_resource_budget_smoke PRIVATE ${CAPTRAW_CORE_MEMORY_WARNINGS})
    add_test(NAME captraw_resource_budget_smoke COMMAND captraw_resource_budget_smoke)
endif()

add_subdirectory(protocol)
add_subdirectory(rpc)
