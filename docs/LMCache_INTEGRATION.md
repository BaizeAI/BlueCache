# LMCache Integration

NIXL DOCA DMA Proxy is designed to accelerate **KV-cache offload** in LMCache deployments. This document explains the integration from an LMCache operator's point of view.

## Why DPU Offload for KV Cache

LMCache stores reusable KV tensors across layers and requests. When the cache working set exceeds GPU HBM, LMCache can evict cold tensors to a remote or local storage tier. The default offload path typically copies data through the Host CPU, which:

- Consumes CPU cycles that could run the inference engine.
- Contends for Host memory bandwidth.
- Adds latency.

The DOCA DMA Proxy backend moves the offload path to the BlueField DPU. The DPU's ARM cores and DMA engine handle the entire GPU↔storage data movement, leaving the Host CPU and memory subsystem free for inference.

## Deployment Topology

```text
┌────────────────────────────────────────┐
│ Host                                   │
│  ┌──────────┐     ┌─────────────────┐  │
│  │ vLLM/    │────▶│ LMCache         │  │
│  │ SGLang   │     │ (NIXL client)   │  │
│  └──────────┘     └────────┬────────┘  │
│                            │          │
│  ┌─────────────────────────┘          │
│  │ NIXL DOCA_DMA_PROXY plugin         │
│  │  - host_pci = 0000:ba:00.0         │
│  │  - gpu_id   = 0                    │
│  └─────────────────────────────────────┘
│                   │
│                   │ PCIe + DOCA DMA
│                   │
└───────────────────┼────────────────────┘
                    │
┌───────────────────┼────────────────────┐
│ BlueField DPU     │                    │
│                   ▼                    │
│          ┌─────────────────┐           │
│          │ dpu_dma_copy    │           │
│          │ agent           │           │
│          └────────┬────────┘           │
│                   │                    │
│                   ▼                    │
│          ┌─────────────────┐           │
│          │ NIXL storage    │           │
│          │ backend         │           │
│          └────────┬────────┘           │
│                   │                    │
│                   ▼                    │
│          ┌─────────────────┐           │
│          │ DPU-local NVMe  │           │
│          │ or object store │           │
│          └─────────────────┘           │
└────────────────────────────────────────┘
```

## Operational Steps

### 1. Install NIXL with the Plugin

On the host, patch and build NIXL:

```bash
cd nixl-doca-dma-proxy
./scripts/patch_nixl.sh /path/to/nixl/source
cd /path/to/nixl/source
meson setup build -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
ninja -C build install
```

### 2. Start the DPU Agent

On the BlueField DPU:

```bash
cd nixl-doca-dma-proxy
mkdir build && cd build
cmake .. -DDOCA_DIR=/opt/mellanox/doca -DNIXL_ROOT=/opt/nvidia/nvda_nixl
make dpu_dma_copy

./dpu-agent/dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4
```

Use `-T` for TCP control mode if DOCA Comch is not configured.

### 3. Configure LMCache

In the LMCache configuration, select NIXL as the transfer backend and point it to the DOCA_DMA_PROXY plugin:

```yaml
# LMCache configuration example
cache_backend: nixl
nixl:
  plugin: DOCA_DMA_PROXY
  plugin_params:
    host_pci: "0000:ba:00.0"
    gpu_id: "0"
    ctrl_mode: "auto"   # or "comch" / "tcp"
    service_name: "gpu_dpu_dma_copy"
```

When `ctrl_mode` is `tcp`, also provide `dpu_host` and `port`.

### 4. Verify Offload

Monitor DPU agent logs for:

- Successful Comch/TCP connection.
- DMA task completion with reported bandwidth.
- Storage backend completion.

On the host, LMCache metrics should show reduced CPU usage during offload compared to a CPU-based path.

## Performance Tuning

- **Staging buffer (`-m`)**: Larger buffers allow larger chunks and deeper pipelining. Ensure `stage_size >= queue_depth * chunk_size`.
- **Queue depth (`-q`)**: 4 or 8 are good starting points.
- **Object size**: The DPU agent chunks large objects automatically. Very small objects may not benefit from DMA offload due to setup overhead.
- **GPU affinity**: The plugin can accept multiple `host_pci` candidates separated by commas. It selects the one with the closest PCIe affinity to the specified `gpu_id`.

## Security Considerations

- The DPU agent performs file I/O under its own process privileges. Restrict the directories it can write to.
- TCP control mode listens on `0.0.0.0:18517` by default. Use host firewall rules or bind to a specific interface if needed.
- Comch mode does not expose a TCP port but relies on correct DOCA Comch representor configuration.
