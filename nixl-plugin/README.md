# DOCA DMA Proxy Plugin

> This plugin is part of the [`nixl-doca-dma-proxy`](https://github.com/<org>/nixl-doca-dma-proxy) project. It is designed to be upstreamed to the NIXL main repository via the `scripts/patch_nixl.sh` helper.

NIXL backend plugin for high-throughput DMA transfers between Host GPU memory and a local BlueField DPU via NVIDIA DOCA DMA and DOCA Communication Channel (Comch).

## Overview

This plugin enables NIXL applications to offload data movement between Host GPU (`VRAM_SEG`) and DPU-resident storage/objects (`OBJ_SEG`) without CPU involvement on the Host side. The actual DMA engine runs on the DPU's ARM cores, which is optimized for moving data across the PCIe complex.

Key characteristics:

- **Scope**: Local Host↔DPU offload only (`supportsRemote() = false`)
- **Memory types**: `VRAM_SEG` (Host GPU) and `OBJ_SEG` (DPU-resident objects)
- **Control plane**: DOCA Comch (default) with TCP fallback
- **Data plane**: DOCA DMA via `doca_mmap_export_pci()` / `doca_mmap_create_from_export()`

## Use Cases

- Persisting GPU tensors to DPU-local NVMe storage
- Offloading GPU data to DPU-side object storage without Host CPU copy
- Loading DPU-resident data directly into GPU memory

## Dependencies

- NVIDIA DOCA SDK (≥ 2.x)
- CUDA Toolkit (≥ 12.x)
- A system with NVIDIA GPU and BlueField DPU
- `nvidia-peermem` or `nvidia_p2p` kernel module loaded

## Build

The plugin is built conditionally. Enable it with:

```bash
meson setup build -Denable_plugins=DOCA_DMA_PROXY
```

If DOCA is not found, the plugin is silently skipped (`required: false`).

> **Note**: This plugin has been verified against **NIXL v1.1.0**. Other NIXL versions may require API or build-system adjustments and have not been tested.

## Runtime Parameters

| Parameter | Type | Required | Default | Description |
|-----------|------|----------|---------|-------------|
| `host_pci` | string | Yes | — | Host-side BlueField PCI address, e.g. `0000:ba:00.0` |
| `ctrl_mode` | string | No | `auto` | Control channel: `comch`, `tcp`, or `auto` |
| `service_name` | string | No | `gpu_dpu_dma_copy` | DOCA Comch service name |
| `dpu_host` | string | No* | — | DPU IP for TCP mode (required if `ctrl_mode=tcp`) |
| `port` | int | No | `18517` | TCP port for control channel |
| `gpu_id` | int | No | `0` | GPU device ID for PCI affinity lookup |

The `host_pci` parameter supports multiple candidates separated by commas, with optional DPU endpoint overrides:

```
host_pci=0000:ba:00.0@192.168.100.2:18517,0000:ca:00.0@192.168.100.3
```

The plugin selects the candidate with the closest PCIe tree affinity to the specified GPU.

## Usage Example

```cpp
nixl_b_params_t params;
params["host_pci"] = "0000:ba:00.0";
params["gpu_id"] = "0";

nixlBackendInitParams init;
init.localAgent = "my_agent";
init.type = "DOCA_DMA_PROXY";
init.customParams = &params;

nixlBackendEngine *engine = new nixlDocaDmaProxyEngine(&init);
if (engine->getInitErr()) {
    // handle initialization failure
}

// Register GPU memory
nixlBlobDesc desc;
desc.addr = (uint64_t)gpu_ptr;
desc.len = buffer_size;
desc.devId = 0;
nixlBackendMD *md;
engine->registerMem(desc, VRAM_SEG, md);

// Register DPU object
nixlBlobDesc obj;
obj.metaInfo = "/dpu/path/to/object";
obj.devId = 0;
nixlBackendMD *obj_md;
engine->registerMem(obj, OBJ_SEG, obj_md);

// ... prepXfer / postXfer / checkXfer ...
```

## DPU Agent

This plugin requires a companion DPU agent running on the BlueField DPU. The agent is maintained in the same project under [`dpu-agent/`](../dpu-agent/).

The agent receives transfer requests from this plugin via the control channel, executes DOCA DMA operations, and delegates final storage delivery to its own NIXL backends (e.g. `POSIX`, `OBJ`).

### Quick Start (DPU Agent)

```bash
# On DPU
dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4

# On Host (COMCH mode)
gpu_dma_copy -o push -p 0000:ba:00.0 -g 0 -f /dpu/path -s 64

# On Host (TCP fallback)
gpu_dma_copy -o push -p 0000:ba:00.0 -g 0 -f /dpu/path -s 64 -T <DPU_IP>
```

## Notes

### COMCH vs TCP

- **COMCH** (default): Uses DOCA Communication Channel. No DPU management IP is required, but the DPU net representor must be correctly configured.
- **TCP**: Uses plain TCP socket on port 18517. Requires the Host to reach the DPU management IP. Used when COMCH is unavailable.

The control channel only carries small messages (operation direction, file path, remote address, export descriptor, status). All bulk data goes through DOCA DMA, not the control channel.

### PCI Address Format

The `host_pci` address is normalized internally. Supported formats:

- `0000:ba:00.0` (full BDF with domain)
- `ba:00.0` (BDF without domain, auto-prefixed with `0000:`)
- `ba:00` (short form)

### Staging Buffer

The DPU agent pre-allocates a reusable staging buffer at startup to avoid per-transfer memory registration overhead. The staging buffer size and DMA chunk size are configurable via the agent's command-line parameters.
