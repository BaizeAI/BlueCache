# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# BlueField DPU Agent for NIXL DOCA DMA Proxy.
#
# Builds:
#   - dpu_dma_copy : DPU-side service (requires DOCA + NIXL)
#   - gpu_dma_copy : Host-side standalone test/client (requires DOCA + CUDA)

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

set(COMMON_C_SOURCES
    src/app_log.c
    src/ctrl_channel.c
    src/comch_ctrl.c
    src/doca_device_utils.c
)

# DPU-side service: always built when the DPU agent is enabled.
if(NOT NIXL_INCLUDE_DIR OR NOT NIXL_LIBRARY OR NOT NIXL_BUILD_LIBRARY)
    message(FATAL_ERROR "NIXL installation not found. DPU agent requires NIXL. "
                        "Set NIXL_ROOT or disable BUILD_DPU_AGENT.")
endif()

include_directories(${NIXL_INCLUDE_DIR})

set(DPU_PROXY_SOURCES
    src/dpu_dma_copy.c
    src/storage_backend.cpp
    ${COMMON_C_SOURCES}
)

add_executable(dpu_dma_copy ${DPU_PROXY_SOURCES})
set_source_files_properties(src/dpu_dma_copy.c PROPERTIES LANGUAGE CXX)
target_link_libraries(dpu_dma_copy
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

# Host-side standalone test/client: built only when CUDA is available and we are not cross-compiling.
include(CheckLanguage)
check_language(CUDA)

if(CMAKE_CUDA_COMPILER AND NOT CMAKE_CROSSCOMPILING)
    enable_language(CUDA)
    set(CMAKE_CUDA_STANDARD 11)
    find_package(CUDAToolkit REQUIRED)

    add_executable(gpu_dma_copy
        src/gpu_dma_copy.cu
        ${COMMON_C_SOURCES}
    )
    target_link_libraries(gpu_dma_copy
        CUDA::cudart
        ${DOCA_DMA_LIB}
        ${DOCA_COMMON_LIB}
        ${DOCA_COMCH_LIB}
    )
    target_compile_options(gpu_dma_copy PRIVATE
        $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler -Wall>
    )
else()
    message(STATUS "CUDA not available or cross-compiling; skipping host gpu_dma_copy build")
endif()
