# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Top-level CMake for nixl-doca-dma-proxy.
#
# This project contains:
#   - common/            : Host-DPU control channel library (CMake)
#   - dpu-agent/         : BlueField DPU proxy service (CMake)
#   - examples/cpp/      : NIXL C++ example (CMake)
#   - examples/standalone: Standalone host test tool (CMake)
#   - nixl-plugin/       : NIXL backend plugin source. It is NOT built here directly;
#                          use scripts/patch_nixl.sh to inject it into a NIXL source tree.

cmake_minimum_required(VERSION 3.18)
project(nixl-doca-dma-proxy
    VERSION 0.7.0
    LANGUAGES C CXX
)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Global options
option(BUILD_DPU_AGENT "Build the BlueField DPU agent" ON)
option(BUILD_EXAMPLES  "Build host-side examples (C++ NIXL example + standalone test tool)" OFF)

# Common control channel library is always added first so other subdirs can link it.
add_subdirectory(common)

if(BUILD_DPU_AGENT)
    add_subdirectory(dpu-agent)
endif()

if(BUILD_EXAMPLES)
    add_subdirectory(examples/cpp)
    add_subdirectory(examples/standalone)
endif()
