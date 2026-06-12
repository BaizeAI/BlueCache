# Examples

This directory contains reference material and standalone programs that show how to use the NIXL DOCA DMA Proxy backend.

## `cpp/`

A minimal C++ program that:

1. Creates a NIXL agent.
2. Loads the `DOCA_DMA_PROXY` backend.
3. Registers GPU memory (`VRAM_SEG`) and a DPU-resident object (`OBJ_SEG`).
4. Performs a `NIXL_WRITE` transfer from GPU to the DPU object.

Build it as part of the top-level CMake project:

```bash
cd build
cmake .. -DNIXL_ROOT=/opt/nvidia/nvda_nixl
make nixl_doca_dma_proxy_example
```

Run it after the DPU agent is started:

```bash
./examples/cpp/nixl_doca_dma_proxy_example 0000:ba:00.0 /tmp/dpu_object.bin
```

## `lmcache/`

See [`lmcache/README.md`](lmcache/README.md) for the KV-cache offload reference architecture.
