# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# C++ examples for the NIXL DOCA DMA Proxy backend.

cmake_minimum_required(VERSION 3.18)

find_package(CUDAToolkit REQUIRED)
find_path(NIXL_INCLUDE_DIR NAMES nixl.h HINTS ${NIXL_ROOT}/include REQUIRED)
find_library(NIXL_LIBRARY NAMES nixl HINTS ${NIXL_ROOT}/lib ${NIXL_ROOT}/lib64 ${NIXL_ROOT}/lib/x86_64-linux-gnu REQUIRED)
find_library(NIXL_BUILD_LIBRARY NAMES nixl_build HINTS ${NIXL_ROOT}/lib ${NIXL_ROOT}/lib64 ${NIXL_ROOT}/lib/x86_64-linux-gnu REQUIRED)

include_directories(${NIXL_INCLUDE_DIR})

add_executable(nixl_doca_dma_proxy_example nixl_doca_dma_proxy_example.cpp)
target_link_libraries(nixl_doca_dma_proxy_example
    CUDA::cudart
    ${NIXL_LIBRARY}
    ${NIXL_BUILD_LIBRARY}
)
set_target_properties(nixl_doca_dma_proxy_example PROPERTIES
    BUILD_RPATH "${NIXL_ROOT}/lib;${NIXL_ROOT}/lib64"
    INSTALL_RPATH "${NIXL_ROOT}/lib;${NIXL_ROOT}/lib64"
)
