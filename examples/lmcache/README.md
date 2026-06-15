# LMCache KV-Cache Offload with NIXL DOCA DMA Proxy

This directory contains the reference integration of LMCache with the NIXL `DOCA_DMA_PROXY` backend for GPU-DPU KV-cache offload.

It includes:

- `lmcache_integration.patch` — Patches needed on top of LMCache v0.4.3 to enable the `DOCA_DMA_PROXY` storage backend.
- `lmcache-config.yaml` — Sample LMCache configuration for the `DOCA_DMA_PROXY` backend.

## Architecture

```text
┌─────────────────────────────────────────────────────────────────────┐
│  Host                                                               │
│  ┌─────────────┐    ┌─────────────┐    ┌─────────────────────────┐ │
│  │ vLLM /      │───▶│   LMCache   │───▶│ NIXL + DOCA_DMA_PROXY   │ │
│  │ SGLang      │    │  Engine     │    │  - export GPU mmap      │ │
│  │             │◀───│             │◀───│  - send control request │ │
│  └─────────────┘    └─────────────┘    └─────────────────────────┘ │
│                   ▲                          │                      │
│                   │ GPU HBM                  │ DOCA Comch / TCP     │
└───────────────────┼──────────────────────────┼──────────────────────┘
                    │                          │
                    │    PCIe                  │  Management Network
                    │                          │
┌───────────────────┼──────────────────────────┼──────────────────────┐
│  BlueField DPU    │                          ▼                      │
│                   │                   ┌─────────────────────────┐   │
│                   │                   │   dpu_dma_copy agent    │   │
│                   │                   │  - import remote mmap   │   │
│                   │                   │  - run DOCA DMA         │   │
│                   │                   │  - POSIX storage backend│   │
│                   │                   └───────────┬─────────────┘   │
│                   │                               │                 │
│                   └───────────────────────────────┘                 │
│                                       │                             │
│                                       ▼                             │
│                          ┌─────────────────────┐                    │
│                          │ DPU-local NVMe      │                    │
│                          └─────────────────────┘                    │
└─────────────────────────────────────────────────────────────────────┘
```

LMCache offloads KV tensors from GPU HBM to DPU-local storage through NIXL. The actual DMA engine runs on the BlueField DPU ARM cores, bypassing the Host CPU.

## Prerequisites

- LMCache v0.4.3 source code
- NIXL v1.1.0 built with the `DOCA_DMA_PROXY` plugin
- BlueField DPU with DOCA runtime
- Host with NVIDIA GPU, DOCA host package, and `nvidia-peermem` loaded

## Step 1: Build and Install NIXL with the Plugin

```bash
cd /path/to/nixl-doca-dma-proxy
./scripts/patch_nixl.sh /path/to/nixl-1.1.0-source
cd /path/to/nixl-1.1.0-source
meson setup build -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
sudo ninja -C build install
```

The default install prefix is `/opt/nvidia/nvda_nixl`.

## Step 2: Start the DPU Agent

On the BlueField DPU:

```bash
cd /path/to/nixl-doca-dma-proxy/dpu-agent
./build/dpu_dma_copy \
    -p 0000:03:00.0 \
    -m 2048 \
    -q 64 \
    -b posix \
    -w 1 \
    -s 64 \
    -T
```

Use `-T` for TCP control mode, or omit it for DOCA Comch mode.

## Step 3: Patch LMCache

The patch is generated from the LMCache `dev` branch against the `main` branch, which corresponds to the LMCache **v0.4.3** release.

```bash
cd /path/to/nixl-doca-dma-proxy/examples/lmcache
./patch_lmcache.sh /path/to/LMCache
```

Or apply the patch manually:

```bash
cd /path/to/LMCache
patch -p1 < /path/to/nixl-doca-dma-proxy/examples/lmcache/lmcache_integration.patch
```

If you want to regenerate the patch yourself:

```bash
cd /path/to/LMCache
git diff main dev > lmcache_integration.patch
```

If the patch fails due to upstream LMCache changes, review the rejected hunks (`*.rej`) and adjust manually. The patch is specifically against **v0.4.3**; newer LMCache versions may require manual adaptation.

## Step 4: Configure LMCache

Use the provided sample configuration:

```bash
cp /path/to/nixl-doca-dma-proxy/examples/lmcache/lmcache-config.yaml /path/to/your/lmcache-config.yaml
```

Edit the environment variables or values to match your environment:

| Variable / Value | Description |
|------------------|-------------|
| `LMCACHE_NIXL_BUFFER_SIZE` | GPU staging buffer size in bytes. Must be aligned to `chunk_size * kv_shape_bytes`. |
| `LMCACHE_HOST_PCI` | Host-side BlueField PCI address, e.g. `0000:ba:00.0` |
| `chunk_size` | KV cache chunk size (tokens) |
| `nixl_backend` | Must be `DOCA_DMA_PROXY` |
| `nixl_backend_params.ctrl_mode` | `comch` or `tcp` |
| `nixl_backend_params.dpu_host` | DPU IP when `ctrl_mode=tcp` |
| `nixl_backend_params.port` | TCP port when `ctrl_mode=tcp` |

See [`lmcache-config.yaml`](lmcache-config.yaml) for the full example.

## Step 5: Run vLLM with LMCache

After patching LMCache and installing it, launch vLLM with the LMCache configuration:

```bash
export LMCACHE_CONFIG_FILE=/path/to/lmcache-config.yaml
export LMCACHE_NIXL_BUFFER_SIZE=1073741824
export LMCACHE_HOST_PCI=0000:ba:00.0
export NIXL_PLUGIN_DIR=/opt/nvidia/nvda_nixl/lib/plugins

python -m vllm.entrypoints.openai.api_server \
    --model <your-model> \
    --kv-transfer-config \
    kv_transfer=LMCacheConnector,\
    kv_role=both,\
    lmcache_config_file=/path/to/lmcache-config.yaml
```

The exact vLLM launch command depends on the LMCache and vLLM versions. Refer to LMCache documentation for the latest integration flags.

## Data Flow

1. **Write (GPU → DPU storage)**
   - vLLM generates KV tensors in GPU HBM.
   - LMCache evicts cold chunks to the NIXL storage backend.
   - The `DOCA_DMA_PROXY` backend exports the GPU buffer and sends a batched request to the DPU agent.
   - The DPU agent imports the GPU mmap and DMAs chunks into its staging buffer.
   - The DPU agent writes chunks to local storage via its POSIX backend.

2. **Read (DPU storage → GPU)**
   - vLLM requests missing KV tensors.
   - LMCache fetches chunks from the NIXL storage backend.
   - The DPU agent reads chunks from storage into the staging buffer.
   - The DPU agent DMAs chunks back to the GPU buffer.

## Tuning

- **NIXL buffer size**: Must be large enough to hold at least one chunk of KV cache and aligned to the chunk byte size. Use the formula in `lmcache-config.yaml`.
- **DPU staging buffer (`-m`)**: Must satisfy `stage_size >= queue_depth * chunk_size`. Increase for larger transfers.
- **Queue depth (`-q`)**: Start with 4 or 8. Diminishing returns are common beyond that.
- **Storage workers (`-w`)**: Increase if storage I/O is the bottleneck.

## Troubleshooting

### NIXL plugin not found at runtime

```bash
export NIXL_PLUGIN_DIR=/opt/nvidia/nvda_nixl/lib/plugins
```

### `toml++/toml.hpp` not found when building NIXL

Disable telemetry plugins:

```bash
cd /path/to/nixl-1.1.0-source
sed -i "s/^subdir('telemetry')/# subdir('telemetry')/" src/plugins/meson.build
meson setup build --wipe -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
```

### Patch does not apply cleanly

If LMCache has diverged from v0.4.3, apply the patch manually by reviewing the changes in `lmcache_integration.patch`. The main integration points are:

- `lmcache/v1/storage_backend/nixl_storage_backend.py` — adds `DOCA_DMA_PROXY` backend support
- `lmcache/v1/cache_engine.py` — lookup/logic adjustments
- `lmcache/v1/memory_management.py` — memory allocator adjustments for NIXL buffers

## References

- [`docs/ARCHITECTURE.md`](../../docs/ARCHITECTURE.md) — Backend design details.
- [`dpu-agent/README.md`](../../dpu-agent/README.md) — DPU agent usage.
- [`examples/python/`](../python/) — Standalone NIXL Python example without LMCache.
