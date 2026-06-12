#!/bin/bash
# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Convenience orchestration script for nixl-doca-dma-proxy.
#
# Usage:
#   ./scripts/build_all.sh [NIXL_SOURCE_DIR]
#
# If NIXL_SOURCE_DIR is provided, the script will first patch NIXL and build it.
# Then it builds the DPU agent and examples.

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
NIXL_SRC="${1:-}"

BUILD_DPU_AGENT="${BUILD_DPU_AGENT:-ON}"
BUILD_EXAMPLES="${BUILD_EXAMPLES:-ON}"

echo "============================================================"
echo "Building nixl-doca-dma-proxy"
echo "============================================================"

# 1. Patch NIXL if requested.
if [ -n "$NIXL_SRC" ]; then
    echo ""
    echo "=== Patching NIXL source: $NIXL_SRC ==="
    "$SCRIPT_DIR/patch_nixl.sh" "$NIXL_SRC"

    echo ""
    echo "=== Building NIXL with DOCA_DMA_PROXY plugin ==="
    if [ ! -d "$NIXL_SRC/build" ]; then
        meson setup "$NIXL_SRC/build" -Denable_plugins=DOCA_DMA_PROXY "$NIXL_SRC"
    fi
    ninja -C "$NIXL_SRC/build"
    echo "[OK] NIXL build complete"
fi

# 2. Build DPU agent and examples.
echo ""
echo "=== Building DPU agent and examples ==="
mkdir -p "$PROJECT_DIR/build"
cd "$PROJECT_DIR/build"
cmake "$PROJECT_DIR" \
    -DBUILD_DPU_AGENT="$BUILD_DPU_AGENT" \
    -DBUILD_EXAMPLES="$BUILD_EXAMPLES" \
    -DCMAKE_BUILD_TYPE=Release
make -j"$(nproc)"

echo ""
echo "============================================================"
echo "Build complete."
echo "  DPU agent:  $PROJECT_DIR/build/dpu-agent/dpu_dma_copy"
echo "  Examples:   $PROJECT_DIR/build/examples/cpp/"
echo "============================================================"
