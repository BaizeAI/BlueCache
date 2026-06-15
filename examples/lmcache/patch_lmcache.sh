#!/bin/bash
# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Apply the DOCA_DMA_PROXY LMCache integration patch to an LMCache v0.4.3 source tree.
#
# Usage:
#   ./patch_lmcache.sh /path/to/lmcache/source

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LMCACHE_SRC="${1:-}"
PATCH_FILE="${SCRIPT_DIR}/lmcache_integration.patch"

if [ -z "$LMCACHE_SRC" ]; then
    echo "Usage: $0 <LMCACHE_SOURCE_DIR>" >&2
    exit 1
fi

if [ ! -d "$LMCACHE_SRC" ]; then
    echo "Error: $LMCACHE_SRC is not a directory" >&2
    exit 1
fi

LMCACHE_SRC="$(cd "$LMCACHE_SRC" && pwd)"

if [ ! -f "$LMCACHE_SRC/setup.py" ] && [ ! -f "$LMCACHE_SRC/pyproject.toml" ]; then
    echo "Warning: $LMCACHE_SRC does not look like an LMCache source tree." >&2
fi

if [ ! -f "$PATCH_FILE" ]; then
    echo "Error: patch file not found: $PATCH_FILE" >&2
    exit 1
fi

# Optional version hint
cd "$LMCACHE_SRC"
if git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    current_ref="$(git rev-parse --abbrev-ref HEAD 2>/dev/null || git rev-parse --short HEAD 2>/dev/null || echo unknown)"
    echo "LMCache source: $LMCACHE_SRC (ref: $current_ref)"
else
    echo "LMCache source: $LMCACHE_SRC"
fi

echo "Patch file: $PATCH_FILE"
echo ""

# Check if patch is already applied by looking for a known marker.
# The dev branch adds DOCA_DMA_PROXY validation in nixl_storage_backend.py.
if grep -q "DOCA_DMA_PROXY" "${LMCACHE_SRC}/lmcache/v1/storage_backend/nixl_storage_backend.py" 2>/dev/null; then
    echo "It looks like the patch has already been applied. Skipping."
    exit 0
fi

echo "Applying patch..."
cd "$LMCACHE_SRC"

if patch -p1 --dry-run -i "$PATCH_FILE" >/dev/null 2>&1; then
    patch -p1 -i "$PATCH_FILE"
else
    echo ""
    echo "Error: patch dry-run failed. The LMCache source may have diverged from v0.4.3." >&2
    echo "Review the rejected hunks (*.rej) and adjust the patch manually if needed." >&2
    exit 1
fi

echo ""
echo "============================================================"
echo "Patch applied successfully."
echo ""
echo "Next steps:"
echo "  1. Install or build LMCache:"
echo "     cd $LMCACHE_SRC"
echo "     pip install -e ."
echo ""
echo "  2. Copy the sample configuration:"
echo "     cp ${SCRIPT_DIR}/lmcache-config.yaml /path/to/your/lmcache-config.yaml"
echo ""
echo "  3. Start the DPU agent and run vLLM with LMCache."
echo "     See ${SCRIPT_DIR}/README.md for details."
echo "============================================================"
