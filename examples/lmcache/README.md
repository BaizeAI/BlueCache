# LMCache KV-Cache Offload Reference Architecture

This document describes how the NIXL DOCA DMA Proxy backend can be used in an [LMCache](https://github.com/LMCache/LMCache) deployment to offload KV caches from GPU memory to DPU-attached storage without Host CPU involvement.

## Motivation

In long-context LLM serving, the KV cache can grow beyond GPU HBM capacity. Traditional offload paths copy GPU data through the Host CPU, consuming CPU cycles and PCIe bandwidth. The DOCA DMA Proxy backend uses the BlueField DPU's ability to DMA directly from the GPU over PCIe, freeing the Host CPU and improving offload throughput.

## Architecture

```text
┌─────────────────────────────────────────────────────────────────────┐
│  Host                                                               │
│  ┌─────────────┐    ┌─────────────┐    ┌─────────────────────────┐ │
│  │ LLM Engine  │───▶│   LMCache   │───▶│ NIXL + DOCA_DMA_PROXY   │ │
│  │  (vLLM/     │    │             │    │  - export GPU mmap      │ │
│  │   SGLang)   │◀───│             │◀───│  - send control request │ │
│  └─────────────┘    └─────────────┘    └─────────────────────────┘ │
│                   ▲                          │                      │
│                   │ GPU HBM                  │ DOCA Comch / TCP     │
└───────────────────┼──────────────────────────┼──────────────────────┘
                    │                          │
                    │    PCIe                  │  Ethernet / PCIe
                    │                          │
┌───────────────────┼──────────────────────────┼──────────────────────┐
│  BlueField DPU    │                          ▼                      │
│                   │                   ┌─────────────────────────┐   │
│                   │                   │   dpu_dma_copy agent    │   │
│                   │                   │  - import remote mmap   │   │
│                   │                   │  - run DOCA DMA         │   │
│                   │                   │  - NIXL storage backend │   │
│                   │                   └───────────┬─────────────┘   │
│                   │                               │                 │
│                   └───────────────────────────────┘                 │
│                                       │                             │
│                                       ▼                             │
│                          ┌─────────────────────┐                    │
│                          │ DPU-local storage   │                    │
│                          │ (NVMe / object)     │                    │
│                          └─────────────────────┘                    │
└─────────────────────────────────────────────────────────────────────┘
```

## Data Flow

1. **Write (GPU → DPU storage)**
   - LMCache identifies a KV tensor to evict or persist.
   - It calls `nixlAgent::createXferReq(NIXL_WRITE, VRAM_SEG, OBJ_SEG, ...)`.
   - The `DOCA_DMA_PROXY` backend exports the GPU buffer and sends a batched request to the DPU agent.
   - The DPU agent imports the GPU mmap, DMAs chunks into a staging buffer, and writes them via its NIXL storage backend.

2. **Read (DPU storage → GPU)**
   - LMCache requests a missing KV tensor.
   - It calls `nixlAgent::createXferReq(NIXL_READ, OBJ_SEG, VRAM_SEG, ...)`.
   - The DPU agent reads chunks from storage into the staging buffer and DMAs them back to the GPU.

## Configuration in LMCache

The exact LMCache configuration depends on the LMCache release. At a high level:

1. Build or install NIXL with the `DOCA_DMA_PROXY` plugin (see project README).
2. Start the DPU agent on the BlueField:
   ```bash
   dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4
   ```
3. Configure LMCache to use NIXL as its transfer backend and specify the plugin parameters:
   ```yaml
   backend: nixl
   nixl_plugin: DOCA_DMA_PROXY
   nixl_plugin_params:
     host_pci: "0000:ba:00.0"
     gpu_id: "0"
     ctrl_mode: "auto"
   ```

## Tuning

- **Staging buffer (`-m`)**: Must be at least `queue_depth * chunk_size`. Increase for larger transfers.
- **Queue depth (`-q`)**: Start with 4 or 8. Diminishing returns are common beyond that.
- **Chunk size (`-c`)**: Defaults to the smaller of the device max DMA task size and `stage_size / queue_depth`. Tune if your storage has strict alignment requirements.

## References

- [`docs/ARCHITECTURE.md`](../../docs/ARCHITECTURE.md) — Backend design details.
- [`dpu-agent/README.md`](../../dpu-agent/README.md) — DPU agent usage.
- [`examples/cpp/`](../cpp/) — Minimal standalone example.
