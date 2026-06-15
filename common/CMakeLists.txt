# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Common host-DPU control channel and DOCA device utilities used by both the
# DPU agent and the standalone host test tool.

cmake_minimum_required(VERSION 3.18)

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

set(COMMON_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app_log.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ctrl_channel.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/comch_ctrl.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/doca_device_utils.c
)

set(COMMON_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include PARENT_SCOPE)

add_library(doca_dma_proxy_common STATIC ${COMMON_SOURCES})
target_include_directories(doca_dma_proxy_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${DOCA_INCLUDE_DIR}
)
