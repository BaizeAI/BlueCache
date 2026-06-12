#!/bin/bash
# SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Start multiple dpu_dma_copy workers for parallel throughput verification.
# Each worker listens on a separate TCP port and auto-restarts on client disconnect.

set -e

PCI="${PCI:-0000:03:00.0}"
BASE_PORT="${BASE_PORT:-18518}"
NUM_WORKERS="${NUM_WORKERS:-4}"
STAGE_MIB="${STAGE_MIB:-64}"
QUEUE_DEPTH="${QUEUE_DEPTH:-4}"
# Auto-detect dpu_dma_copy binary location
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ -z "${DPU_DMA_COPY:-}" ] || [ ! -x "$DPU_DMA_COPY" ]; then
    if [ -x "$SCRIPT_DIR/../build-dpu/dpu_dma_copy" ]; then
        DPU_DMA_COPY="$SCRIPT_DIR/../build-dpu/dpu_dma_copy"
    elif [ -x "$SCRIPT_DIR/dpu_dma_copy" ]; then
        DPU_DMA_COPY="$SCRIPT_DIR/dpu_dma_copy"
    elif [ -x "./dpu_dma_copy" ]; then
        DPU_DMA_COPY="./dpu_dma_copy"
    else
        echo "Error: dpu_dma_copy not found. Please set DPU_DMA_COPY env var or build first." >&2
        exit 1
    fi
fi

echo "============================================================"
echo "DPU Parallel Worker Launcher (Auto-restart)"
echo "============================================================"
echo "PCI:         $PCI"
echo "Base port:   $BASE_PORT"
echo "Workers:     $NUM_WORKERS"
echo "Stage:       ${STAGE_MIB} MiB"
echo "Queue depth: $QUEUE_DEPTH"
echo "============================================================"

PIDS=""

for i in $(seq 0 $((NUM_WORKERS-1))); do
    PORT=$((BASE_PORT + i))
    LOG="/tmp/dpu_worker_${PORT}.log"
    
    # Launch each worker in a background subshell with auto-restart
    (
        while true; do
            echo "[$(date '+%Y-%m-%d %H:%M:%S')] Worker $i starting on port $PORT" >> "$LOG"
            $DPU_DMA_COPY -p "$PCI" -m "$STAGE_MIB" -q "$QUEUE_DEPTH" -T -P "$PORT" >> "$LOG" 2>&1 || true
            echo "[$(date '+%Y-%m-%d %H:%M:%S')] Worker $i exited, restarting in 1s..." >> "$LOG"
            sleep 1
        done
    ) &
    PID=$!
    PIDS="$PIDS $PID"
    echo "[Worker $i] Auto-restart loop PID=$PID port=$PORT log=$LOG"
done

echo ""
echo "All $NUM_WORKERS workers started with auto-restart."
echo "Press Ctrl+C to stop."
echo ""

cleanup() {
    echo ""
    echo "Stopping workers..."
    for pid in $PIDS; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    # Also kill any lingering dpu_dma_copy processes on our ports
    for i in $(seq 0 $((NUM_WORKERS-1))); do
        PORT=$((BASE_PORT + i))
        pkill -f "dpu_dma_copy.*-P $PORT" 2>/dev/null || true
    done
    echo "Stopped."
    exit 0
}

trap cleanup INT TERM

wait

