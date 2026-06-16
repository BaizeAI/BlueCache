#!/bin/bash
# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Build the standalone host-side BlueCache test tool (blue-cache-host).

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(dirname "$(dirname "$SCRIPT_DIR")")"
BUILD_DIR="${SCRIPT_DIR}/../build-host"

mkdir -p "$BUILD_DIR"

echo "=== Building standalone host-side BlueCache client ==="

cmake -S "$PROJECT_DIR" -B "$BUILD_DIR" \
    -DBUILD_DPU_AGENT=OFF \
    -DBUILD_EXAMPLES=ON \
    -DCMAKE_BUILD_TYPE=Release \
    -DDOCA_DIR="${DOCA_DIR:-/opt/mellanox/doca}"

cmake --build "$BUILD_DIR" --target blue-cache-host -j"$(nproc)"

echo ""
echo "Build complete:"
echo "  ${BUILD_DIR}/examples/standalone/blue-cache-host"
echo ""
echo "Push GPU -> DPU file:"
echo "  ./blue-cache-host -o push -p <HOST_BF_PCI> -g <GPU_ID> -f <DPU_FILE> -s <SIZE_MiB> [-S service]"
echo ""
echo "Pull DPU file -> GPU:"
echo "  ./blue-cache-host -o pull -p <HOST_BF_PCI> -g <GPU_ID> -f <DPU_FILE> [-O LOCAL_OUT] [-S service]"
