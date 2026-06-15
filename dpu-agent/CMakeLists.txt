# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# BlueField DPU Agent for NIXL DOCA DMA Proxy.
#
# Builds:
#   - dpu_dma_copy : DPU-side service (requires DOCA + NIXL)

cmake_minimum_required(VERSION 3.18)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(DEFINED ENV{DOCA_DIR})
    set(DOCA_DIR "$ENV{DOCA_DIR}" CACHE PATH "Path to DOCA SDK installation")
else()
    set(DOCA_DIR "/opt/mellanox/doca" CACHE PATH "Path to DOCA SDK installation")
endif()

if(DEFINED ENV{NIXL_ROOT})
    set(NIXL_ROOT "$ENV{NIXL_ROOT}" CACHE PATH "Path to NIXL installation")
else()
    set(NIXL_ROOT "/opt/nvidia/nvda_nixl" CACHE PATH "Path to NIXL installation")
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

find_path(NIXL_INCLUDE_DIR
    NAMES nixl.h
    HINTS ${NIXL_ROOT}/include
)
find_library(NIXL_LIBRARY
    NAMES nixl
    HINTS ${NIXL_ROOT}/lib ${NIXL_ROOT}/lib64 ${NIXL_ROOT}/lib/x86_64-linux-gnu
)
find_library(NIXL_BUILD_LIBRARY
    NAMES nixl_build
    HINTS ${NIXL_ROOT}/lib ${NIXL_ROOT}/lib64 ${NIXL_ROOT}/lib/x86_64-linux-gnu
)

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include ${DOCA_INCLUDE_DIR})

# DPU-side service: always built when the DPU agent is enabled.
if(NOT NIXL_INCLUDE_DIR OR NOT NIXL_LIBRARY OR NOT NIXL_BUILD_LIBRARY)
    message(FATAL_ERROR "NIXL installation not found. DPU agent requires NIXL. "
                        "Set NIXL_ROOT or disable BUILD_DPU_AGENT.")
endif()

include_directories(${NIXL_INCLUDE_DIR})

add_executable(dpu_dma_copy
    src/dpu_dma_copy.c
    src/storage_backend.cpp
)
set_source_files_properties(src/dpu_dma_copy.c PROPERTIES LANGUAGE CXX)
target_link_libraries(dpu_dma_copy
    doca_dma_proxy_common
    ${DOCA_DMA_LIB}
    ${DOCA_COMMON_LIB}
    ${DOCA_COMCH_LIB}
    ${NIXL_LIBRARY}
    ${NIXL_BUILD_LIBRARY}
    pthread
)
target_compile_options(dpu_dma_copy PRIVATE -Wall -Wextra)
set_target_properties(dpu_dma_copy PROPERTIES
    BUILD_RPATH "${NIXL_ROOT}/lib;${NIXL_ROOT}/lib64"
    INSTALL_RPATH "${NIXL_ROOT}/lib;${NIXL_ROOT}/lib64"
)
