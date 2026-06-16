# Examples

This directory contains reference material and standalone programs that show how to use the BlueCache `BLUE_CACHE` backend.

## `python/`

A Python program using the NIXL Python API and PyTorch to perform batched GPU ↔ DPU transfers.

See [`python/README.md`](python/README.md) for requirements and usage.

## `cpp/`

A minimal C++ program that:

1. Creates a NIXL agent.
2. Loads the `BLUE_CACHE` backend.
3. Registers GPU memory (`VRAM_SEG`) and a DPU-resident object (`OBJ_SEG`).
4. Performs a `NIXL_WRITE` transfer from GPU to the DPU object.

**Dependencies**: NIXL + CUDA Toolkit

Build it as part of the top-level CMake project:

```bash
cd build
cmake .. -DNIXL_ROOT=/opt/nvidia/nvda_nixl -DBUILD_EXAMPLES=ON
make nixl_blue_cache_example
```

Run it after the DPU agent is started:

```bash
./examples/cpp/nixl_blue_cache_example 0000:ba:00.0 /tmp/dpu_object.bin
```

## `standalone/`

A standalone host-side test tool (`blue-cache-host`) that directly drives the DPU agent via DOCA Comch/TCP **without using NIXL**. This is useful for validating the basic GPU<->DPU DMA path before integrating the NIXL plugin.

**Dependencies**: DOCA + CUDA Toolkit (no NIXL required)

Build it:

```bash
cd examples/standalone
./scripts/build_host.sh
```

Or from the top-level:

```bash
cd build
cmake .. -DBUILD_DPU_AGENT=OFF -DBUILD_EXAMPLES=ON
make blue-cache-host
```

Run it after the DPU agent is started:

```bash
./examples/standalone/build-host/blue-cache-host \
    -o push -p 0000:ba:00.0 -g 0 -f /tmp/test.bin -s 64
```

## `lmcache/`

LMCache + vLLM reference integration for KV-cache offload.

Contents:

- `lmcache_integration.patch` — Patches required on top of LMCache v0.4.3.
- `lmcache-config.yaml` — Sample configuration for the `BLUE_CACHE` backend.

See [`lmcache/README.md`](lmcache/README.md) for the full setup, patch instructions, and tuning guide.
