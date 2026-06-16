#!/bin/bash
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
BUILD_DIR="${PROJECT_DIR}/build-dpu"

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"

echo "=== Building BlueCache DPU agent ==="

cmake "$PROJECT_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CROSSCOMPILING=ON \
    -DDOCA_DIR="${DOCA_DIR:-/opt/mellanox/doca}"

make -j"$(nproc)" blue-cache

echo ""
echo "Build complete:"
echo "  ${BUILD_DIR}/blue-cache"
echo ""
echo "Run:"
echo "  ./blue-cache -p <DPU_DMA_PCI> [-r rep_pci] [-m stage_mib] [-c chunk_mib] [-q queue_depth] [-S service]"
