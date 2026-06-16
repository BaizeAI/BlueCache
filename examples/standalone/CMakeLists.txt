# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Standalone host-side test tool (blue-cache-host) for the DPU agent.
#
# This tool does NOT depend on NIXL. It directly uses DOCA Comch/TCP to drive
# the DPU agent and is useful for validating the basic GPU<->DPU DMA path.

cmake_minimum_required(VERSION 3.18)

find_package(CUDAToolkit)
if(NOT CUDAToolkit_FOUND)
    message(STATUS "CUDA Toolkit not found; skipping standalone host tool")
    return()
endif()

if(DEFINED ENV{DOCA_DIR})
    set(DOCA_DIR "$ENV{DOCA_DIR}" CACHE PATH "Path to DOCA SDK installation")
else()
    set(DOCA_DIR "/opt/mellanox/doca" CACHE PATH "Path to DOCA SDK installation")
endif()

find_path(DOCA_INCLUDE_DIR
    NAMES doca_dma.h
    PATHS ${DOCA_DIR}/include /opt/mellanox/doca/include /usr/include
    REQUIRED
)
find_library(DOCA_DMA_LIB doca_dma
    PATHS ${DOCA_DIR}/lib/x86_64-linux-gnu ${DOCA_DIR}/lib/aarch64-linux-gnu ${DOCA_DIR}/lib64
    REQUIRED
)
find_library(DOCA_COMMON_LIB doca_common
    PATHS ${DOCA_DIR}/lib/x86_64-linux-gnu ${DOCA_DIR}/lib/aarch64-linux-gnu ${DOCA_DIR}/lib64
    REQUIRED
)
find_library(DOCA_COMCH_LIB doca_comch
    PATHS ${DOCA_DIR}/lib/x86_64-linux-gnu ${DOCA_DIR}/lib/aarch64-linux-gnu ${DOCA_DIR}/lib64
    REQUIRED
)

add_executable(blue-cache-host src/blue_cache_host.cu)
target_link_libraries(blue-cache-host
    blue_cache_common
    CUDA::cudart
    ${DOCA_DMA_LIB}
    ${DOCA_COMMON_LIB}
    ${DOCA_COMCH_LIB}
)
target_compile_options(blue-cache-host PRIVATE
    $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler -Wall>
)
