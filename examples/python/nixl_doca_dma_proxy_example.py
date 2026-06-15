#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""
DOCA_DMA_PROXY NIXL Plugin Python Example (with Batch Transfer Support)

Demonstrates Host GPU <-> DPU file transfer via NIXL Python API using
 the DOCA_DMA_PROXY backend (COMCH or TCP control channel).

Supports both single-file and batched multi-segment transfers.

Usage:
    # Single push (Host GPU -> DPU file)
    python nixl_doca_dma_proxy_example.py -o push -p 0000:1a:00.0 -f /tmp/test.bin -s 64 -g 0

    # Batch push (Host GPU -> DPU multiple files)
    python nixl_doca_dma_proxy_example.py -o push -p 0000:1a:00.0 -f /tmp/test.bin -s 64 -g 0 --batch-size 8

    # Single pull (DPU file -> Host GPU)
    python nixl_doca_dma_proxy_example.py -o pull -p 0000:1a:00.0 -f /tmp/test.bin -g 0

    # Batch pull (DPU multiple files -> Host GPU)
    python nixl_doca_dma_proxy_example.py -o pull -p 0000:1a:00.0 -f /tmp/test.bin -g 0 --batch-size 8

Requirements:
    - nixl python package installed (pip install nixl[cu12] or cu13)
    - PyTorch with CUDA support
    - DOCA 3.3 runtime on the host
    - DPU side running dpu_dma_copy daemon
"""

import argparse
import sys
import time

import torch

from nixl._api import nixl_agent, nixl_agent_config
from nixl.logging import get_logger

logger = get_logger(__name__)


def parse_args():
    parser = argparse.ArgumentParser(description="NIXL DOCA_DMA_PROXY Python Example")
    parser.add_argument("-o", "--mode", required=True, choices=["push", "pull"],
                        help="Transfer mode: push or pull")
    parser.add_argument("-p", "--host-pci", required=True,
                        help=(
                            "Host-side BlueField PCI address or endpoint list, e.g. "
                            "0000:1a:00.0 or "
                            "0000:9a:00.0@10.75.70.128:18517,0000:ba:00.0@10.75.70.129:18517"
                        ))
    parser.add_argument("-f", "--dpu-path", required=True,
                        help="DPU object key prefix (e.g., /tmp/test_obj). "
                             "Used as a key in DPU memory pool, not a real file.")
    parser.add_argument("-s", "--size-mib", type=int, default=0,
                        help="Transfer size in MiB per segment (push: required; pull: optional, "
                             "default 0 means auto-detect via file size)")
    parser.add_argument("-g", "--gpu-id", type=int, default=0,
                        help="GPU ID (default: 0)")
    parser.add_argument("-m", "--ctrl-mode", default="auto",
                        choices=["auto", "comch", "tcp"],
                        help="Control channel mode (default: auto)")
    parser.add_argument("-d", "--dpu-host",
                        help="DPU IP for TCP mode (e.g., 192.168.100.2)")
    parser.add_argument("-P", "--port", type=int, default=18517,
                        help="TCP port (default: 18517)")
    parser.add_argument("-S", "--service-name", default="gpu_dpu_dma_copy",
                        help="COMCH service name (default: gpu_dpu_dma_copy)")
    parser.add_argument("-O", "--output",
                        help="Output file path for pull mode (default: /tmp/test_pulled.bin)")
    parser.add_argument("-b", "--batch-size", type=int, default=1,
                        help="Number of segments to transfer in one batch (default: 1)")
    return parser.parse_args()


def main():
    args = parse_args()

    is_push = args.mode == "push"
    batch_size = args.batch_size
    if is_push and args.size_mib <= 0:
        logger.error("Push mode requires -s <SIZE_MiB>")
        sys.exit(1)

    seg_size = args.size_mib * 1024 * 1024
    total_size = seg_size * batch_size
    agent_name = "test_doca_dma_agent_py"

    logger.info("=" * 60)
    logger.info("NIXL DOCA_DMA_PROXY Python Example")
    logger.info("Mode: %s  Batch: %d  Host PCI: %s  GPU: %d",
                args.mode, batch_size, args.host_pci, args.gpu_id)
    if is_push:
        logger.info("Segment size: %d MiB (%d bytes), Total: %d MiB",
                    args.size_mib, seg_size, args.size_mib * batch_size)
    logger.info("=" * 60)

    if not torch.cuda.is_available():
        logger.error("CUDA is not available")
        sys.exit(1)

    # ------------------------------------------------------------------
    # 1. Create NIXL agent
    # ------------------------------------------------------------------
    logger.info("[1] Creating NIXL agent...")
    config = nixl_agent_config(backends=[])
    agent = nixl_agent(agent_name, config)
    logger.info("Agent created: %s", agent_name)

    # ------------------------------------------------------------------
    # 2. Check plugin availability
    # ------------------------------------------------------------------
    plugins = agent.get_plugin_list()
    if "DOCA_DMA_PROXY" not in plugins:
        logger.error("DOCA_DMA_PROXY plugin not available. Plugins: %s", plugins)
        sys.exit(1)
    logger.info("DOCA_DMA_PROXY plugin available")

    # ------------------------------------------------------------------
    # 3. Create backend
    # ------------------------------------------------------------------
    logger.info("[2] Creating DOCA_DMA_PROXY backend...")
    backend_params = {
        "host_pci": args.host_pci,
        "gpu_id": str(args.gpu_id),
        "service_name": args.service_name,
        "ctrl_mode": args.ctrl_mode,
    }
    if args.dpu_host:
        backend_params["dpu_host"] = args.dpu_host
        backend_params["port"] = str(args.port)

    agent.create_backend("DOCA_DMA_PROXY", backend_params)
    logger.info("Backend created successfully")

    # ------------------------------------------------------------------
    # 4. Prepare GPU buffer (single contiguous allocation for all segments)
    # ------------------------------------------------------------------
    logger.info("[3] Preparing GPU buffer on GPU %d...", args.gpu_id)
    torch.cuda.set_device(args.gpu_id)

    if is_push:
        gpu_buffer = torch.empty(total_size, dtype=torch.uint8, device=f"cuda:{args.gpu_id}")
        # Fill each segment with a unique pattern
        for i in range(batch_size):
            seg = gpu_buffer[i * seg_size : (i + 1) * seg_size]
            seg.fill_(i + 1)
        torch.cuda.synchronize()
        logger.info("GPU buffer allocated: addr=0x%x, size=%d bytes (%d segments)",
                    gpu_buffer.data_ptr(), total_size, batch_size)
    else:
        # Pull mode: allocate staging buffer.
        # If -s is not given, we need to determine segment size from DPU files.
        # For simplicity, assume all segments have the same size as the first file.
        if args.size_mib > 0:
            pull_buffer_size = total_size
        else:
            import os
            first_file = f"{args.dpu_file}.0" if batch_size > 1 else args.dpu_file
            if os.path.exists(first_file):
                file_size = os.path.getsize(first_file)
                seg_size = file_size
                pull_buffer_size = seg_size * batch_size
                logger.info("Auto-detected segment size from %s: %d bytes", first_file, seg_size)
            else:
                logger.error("Cannot determine pull size: %s not found and -s not given", first_file)
                sys.exit(1)
        gpu_buffer = torch.empty(pull_buffer_size, dtype=torch.uint8, device=f"cuda:{args.gpu_id}")
        gpu_buffer.fill_(0)
        torch.cuda.synchronize()
        logger.info("GPU buffer pre-allocated: addr=0x%x, size=%d bytes (%d segments)",
                    gpu_buffer.data_ptr(), pull_buffer_size, batch_size)
        total_size = pull_buffer_size
        seg_size = total_size // batch_size

    # ------------------------------------------------------------------
    # 5. Register VRAM (single registration for the whole buffer)
    # ------------------------------------------------------------------
    logger.info("[4] Registering GPU memory...")
    vram_reg = agent.register_memory(gpu_buffer, backends=["DOCA_DMA_PROXY"])
    if not vram_reg:
        logger.error("Failed to register VRAM")
        sys.exit(1)
    logger.info("VRAM registered (single contiguous region)")

    # ------------------------------------------------------------------
    # 6. Register OBJ(s)
    # ------------------------------------------------------------------
    logger.info("[5] Registering %d DPU object segment(s)...", batch_size)
    obj_regs = []
    dpu_paths = []
    for i in range(batch_size):
        if batch_size == 1:
            dpu_path = args.dpu_path
        else:
            dpu_path = f"{args.dpu_path}.{i}"
        dpu_paths.append(dpu_path)
        obj_reg = agent.register_memory(
            [(0, seg_size, 0, dpu_path)],
            "OBJ",
            backends=["DOCA_DMA_PROXY"],
        )
        if not obj_reg:
            logger.error("Failed to register OBJ: %s", dpu_path)
            sys.exit(1)
        obj_regs.append(obj_reg)
        logger.info("  Object registered: %s", dpu_path)

    # ------------------------------------------------------------------
    # 6.5 Query OBJ existence (test query_memory)
    # ------------------------------------------------------------------
    logger.info("[5.5] Querying object existence...")
    try:
        resp = agent.query_memory(
            [(0, 0, 0, dpu_paths[0])],
            "DOCA_DMA_PROXY",
            mem_type="OBJ",
        )
        if resp and resp[0] is not None:
            logger.info("  Query result: object EXISTS")
        else:
            logger.info("  Query result: object NOT FOUND")
    except Exception as e:
        logger.warning("  query_memory raised: %s", e)

    # ------------------------------------------------------------------
    # 7. Build transfer descriptors (multi-segment for batch)
    # ------------------------------------------------------------------
    logger.info("[6] Creating transfer request (%d segments)...", batch_size)
    local_descs = []
    remote_descs = []
    for i in range(batch_size):
        local_descs.append((gpu_buffer.data_ptr() + i * seg_size, seg_size, args.gpu_id))
        remote_descs.append((0, seg_size, 0))

    local_xfer = agent.get_xfer_descs(local_descs, "VRAM")
    remote_xfer = agent.get_xfer_descs(remote_descs, "OBJ")

    op = "WRITE" if is_push else "READ"
    xfer_handle = agent.initialize_xfer(op, local_xfer, remote_xfer, agent_name)
    if not xfer_handle:
        logger.error("Failed to create transfer request")
        sys.exit(1)
    logger.info("Transfer request created (%s, %d segments)", op, batch_size)

    # ------------------------------------------------------------------
    # 8. Post and wait
    # ------------------------------------------------------------------
    logger.info("[7] Posting transfer...")
    start = time.time()
    state = agent.transfer(xfer_handle)
    if state == "ERR":
        logger.error("Failed to post transfer")
        sys.exit(1)

    while True:
        state = agent.check_xfer_state(xfer_handle)
        if state == "ERR":
            logger.error("Transfer failed")
            sys.exit(1)
        if state == "DONE":
            break
        time.sleep(0.01)

    torch.cuda.synchronize()

    elapsed = time.time() - start
    logger.info("Transfer completed in %.6f s", elapsed)
    if elapsed > 0:
        gbps = (total_size / elapsed) / 1e9
        logger.info("Host end-to-end throughput: %.2f GB/s", gbps)

    # ------------------------------------------------------------------
    # 9. Verification
    # ------------------------------------------------------------------
    if is_push:
        logger.info("[8] Verifying pushed GPU data sample...")
        all_ok = True
        for i in range(batch_size):
            seg = gpu_buffer[i * seg_size : (i + 1) * seg_size]
            sample = seg[:16].cpu()
            ok = torch.all(sample == (i + 1)).item()
            if not ok:
                logger.error("  Segment %d sample check FAILED", i)
                all_ok = False
        logger.info("Sample check: %s", "PASS" if all_ok else "FAIL")
    else:
        logger.info("[8] Saving pulled data to local file(s)...")
        output_path = args.output or "/tmp/test_pulled.bin"
        for i in range(batch_size):
            if batch_size == 1:
                path = output_path
            else:
                path = f"{output_path}.{i}"
            seg = gpu_buffer[i * seg_size : (i + 1) * seg_size]
            cpu_data = seg.cpu().numpy().tobytes()
            with open(path, "wb") as f:
                f.write(cpu_data)
            logger.info("  Saved segment %d (%d bytes) to %s", i, len(cpu_data), path)

        # Verify first few bytes of each segment
        for i in range(batch_size):
            seg = gpu_buffer[i * seg_size : (i + 1) * seg_size]
            sample = seg[:16].cpu()
            logger.info("  Segment %d sample bytes: %s", i, sample.tolist())

    # ------------------------------------------------------------------
    # 10. Cleanup
    # ------------------------------------------------------------------
    logger.info("[9] Cleaning up...")
    agent.release_xfer_handle(xfer_handle)
    agent.deregister_memory(vram_reg, backends=["DOCA_DMA_PROXY"])
    for obj_reg in obj_regs:
        agent.deregister_memory(obj_reg, backends=["DOCA_DMA_PROXY"])
    del gpu_buffer
    logger.info("Cleanup complete")

    logger.info("=" * 60)
    logger.info("Test completed successfully!")
    logger.info("=" * 60)


if __name__ == "__main__":
    main()
