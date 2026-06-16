# blue-cache

`blue-cache` is the DPU-side agent of [BlueCache](../README.md). It runs on the BlueField DPU ARM cores and executes DOCA DMA operations requested by the host-side NIXL `BLUE_CACHE` plugin.

The matching standalone host test client (no NIXL required) is in [`examples/standalone/`](../examples/standalone/).

## Overview

`blue-cache` provides a simple request/response service for GPU↔DPU DMA transfers:

- **Push**: Host GPU → DPU-local object or file.
- **Pull**: DPU-local object or file → Host GPU.

It works together with the host-side NIXL plugin:

- Host application (e.g. LMCache) uses NIXL with the `BLUE_CACHE` backend.
- The `BLUE_CACHE` backend registers GPU buffers as `VRAM_SEG`, exports them over PCIe via DOCA DMA, and forwards transfer requests to `blue-cache` over the control channel.
- `blue-cache` imports the remote GPU mmap, runs chunked DMA into a DPU-side staging buffer, and delegates final storage I/O to its pluggable storage backends.

### Control plane

- **COMCH mode** (default): uses DOCA Communication Channel; no routable DPU IP required.
- **TCP mode** (`-T`): fallback using a plain TCP socket on port `18517`.

### Data plane

DOCA DMA with `doca_mmap_export_pci()` (host) / `doca_mmap_create_from_export()` (DPU).

### Storage backends

`blue-cache` can land data in multiple tiers through its storage backend abstraction (`storage_backend.cpp`):

| Backend | NIXL Segment | Tier | Description |
|---|---|---|---|
| `posix` | `FILE_SEG` | DPU-local | POSIX files on DPU-local storage. |
| `xdfs` | `OBJ_SEG` | Remote Storage | Object storage via XDFS. |
| `xdfs_kv` | `OBJ_SEG` | Remote Storage | Object storage with key validation via XDFS. |

Select the backend with the `-b` option. The default is `posix`.

## Design

`blue-cache` provides the core pieces needed for host-driven DMA offload:

- One persistent staging buffer allocated at startup and reused across transfers.
- Chunked DMA pipeline so a single transfer does not have to fit in one task.
- Control-plane abstraction (`ctrl_channel`) supporting both COMCH and TCP backends.
- Pluggable storage backend for DPU-local files or remote object stores.
- Shared control-plane utilities (`app_log`, `ctrl_channel`, `comch_ctrl`, `doca_device_utils`) in [`common/`](../common/).

Transfer flow:

1. Host allocates a GPU buffer.
2. Host exports the GPU memory via the host-side BlueField PCI function.
3. Host sends the request over COMCH/TCP, including the target object key or file path, remote address, and export descriptor.
4. DPU imports the remote mmap.
5. DPU runs chunked DMA into the staging buffer.
6. For `push`, chunks are written to the selected storage backend.
7. For `pull`, chunks are read from the selected storage backend into the staging buffer and then DMA'd to the host GPU.

## Repository Layout

```text
.
├── CMakeLists.txt
├── README.md
├── include/
│   ├── dpu_runtime.hpp
│   ├── storage_backend.h
│   └── dma_transfer.h -> ../common/include/dma_transfer.h
├── src/
│   ├── blue_cache_agent.c
│   └── storage_backend.cpp
└── scripts/
    ├── build_dpu.sh
    ├── preflight_check.sh
    └── start_dpu_workers.sh
```

## Requirements

### Host

- x86 host
- NVIDIA GPU with GPUDirect RDMA support
- CUDA Toolkit
- DOCA host package
- `nvidia-peermem` loaded
- Host-side BlueField PCI function visible, e.g. `0000:ba:00.0`

### DPU

- BlueField DPU
- DOCA DPU package
- Installed NIXL (`blue-cache` uses NIXL storage backends on the DPU)
- DPU-side DMA PCI function visible, e.g. `0000:03:00.0`

## Build

### Host standalone test tool

The standalone host test tool is in [`examples/standalone/`](../examples/standalone/):

```bash
cd ../examples/standalone
chmod +x scripts/build_host.sh
./scripts/build_host.sh
```

Output:

```bash
examples/standalone/build-host/examples/standalone/blue-cache-host
```

### Build blue-cache

```bash
chmod +x scripts/build_dpu.sh
./scripts/build_dpu.sh
```

Output:

```bash
build-dpu/blue-cache
```

Or build `blue-cache` from the project root:

```bash
cd /path/to/BlueCache
mkdir -p build && cd build
cmake .. -DBUILD_EXAMPLES=OFF -DDOCA_DIR=/opt/mellanox/doca
make blue-cache
```

## Run

### 1. Start blue-cache

COMCH mode (default):

```bash
./build-dpu/blue-cache -p 0000:03:00.0 -m 256 -q 4
```

TCP mode (fallback):

```bash
./build-dpu/blue-cache -p 0000:03:00.0 -m 256 -q 4 -T
```

DPU options:

- `-p`: DPU-side DMA PCI address
- `-m`: DPU staging buffer size in MiB
- `-c`: Single DMA chunk size in MiB (auto-selected by default)
- `-q`: Concurrent DMA task count (default `4`)
- `-r`: DPU-side representor PCI address (auto-selected by default, COMCH only)
- `-S`: Comch service name (default `blue-cache`, COMCH only)
- `-P`: TCP port to listen on when using `-T` (default `18517`)
- `-b`: Storage backend: `posix` (default), `xdfs`, or `xdfs_kv`
- `-w`: Number of storage workers
- `-s`: Storage chunk size in MiB
- `-d`: Use `O_DIRECT` for POSIX storage I/O
- `-T`: Use TCP control plane instead of COMCH

On startup the service prints the available DMA device, staging buffer size, maximum task size, and the effective chunk size / queue depth.

### 2. Host GPU → DPU object/file

COMCH mode:

```bash
../examples/standalone/build-host/examples/standalone/blue-cache-host \
    -o push -p 0000:ba:00.0 -g 3 -f /tmp/on_dpu.bin -s 256
```

TCP mode:

```bash
../examples/standalone/build-host/examples/standalone/blue-cache-host \
    -o push -p 0000:ba:00.0 -g 3 -f /tmp/on_dpu.bin -s 256 -T <DPU_IP>
```

Host options:

- `-o push/pull`: transfer direction
- `-p`: host-side BlueField PCI address
- `-g`: GPU ID
- `-f`: target/source object key or file path on the DPU
- `-s`: allocate a synthetic GPU buffer of the given size in MiB
- `-i`: copy a local file into GPU memory before pushing
- `-O`: write pulled GPU data to a local file
- `-b`: fill pattern byte for synthetic GPU buffers (default `0x5a`)
- `-S`: Comch service name (COMCH only)
- `-T <DPU_IP>`: use TCP control plane and connect to this DPU IP

### 3. DPU object/file → Host GPU

COMCH mode:

```bash
../examples/standalone/build-host/examples/standalone/blue-cache-host \
    -o pull -p 0000:ba:00.0 -g 3 -f /tmp/on_dpu.bin -O /tmp/from_gpu.bin
```

TCP mode:

```bash
../examples/standalone/build-host/examples/standalone/blue-cache-host \
    -o pull -p 0000:ba:00.0 -g 3 -f /tmp/on_dpu.bin -T <DPU_IP> -O /tmp/from_gpu.bin
```

## LMCache Integration

For production KV-cache offload with LMCache + vLLM, use the NIXL `BLUE_CACHE` backend on the host and run `blue-cache` on the DPU. See [`examples/lmcache/`](../examples/lmcache/) for the patch and configuration.

## Performance Notes

The DPU and host report different throughput numbers:

- DPU prints DMA time and DMA bandwidth.
- Host prints end-to-end time and end-to-end bandwidth.

They usually differ because the host number includes control-message round trips, DPU storage I/O, and staging-buffer chunk pipelining. The DPU `dma_bandwidth_gbps` is the closest to raw PCIe DMA bandwidth.

## Tuning

### Chunk size

A single DMA task cannot exceed the device limit. The program reads:

```c
doca_dma_cap_task_memcpy_get_max_buf_size(...)
```

If `-c` is not given, the chunk size is the smaller of:

- the device maximum task size
- `staging_buffer_size / queue_depth`

### Queue depth

`-q` controls how many DMA tasks the DPU submits in a batch. Good starting points:

- `-q 1`
- `-q 4`
- `-q 8`

Larger is not always better; many platforms saturate around `4` or `8`.

### Staging buffer

`-m` must satisfy:

```text
staging_size >= queue_depth * chunk_size
```

Increase `-m` before increasing chunk size or queue depth.

## Notes

### Control plane: COMCH vs TCP

The control plane only carries small messages: direction, object/file path, remote address, export descriptor, and status responses. Bulk data always uses DOCA DMA, not the control channel.

- **COMCH mode**: uses DOCA Comch; does not require a routable DPU IP, but relies on correct net representor configuration on the DPU.
- **TCP mode**: uses a plain TCP socket on port `18517`; requires the host to reach the DPU management IP. Use this when COMCH is unavailable.

### Staging buffer reuse

Re-allocating and registering a large local buffer on the DPU for every transfer inflates end-to-end latency. `blue-cache` registers one staging buffer at startup and reuses it.

### Alignment warnings

A message such as:

```text
Memory range isn't aligned to 64B
```

is usually a performance hint rather than a hard failure. The DPU staging buffer is aligned to `4096` bytes; GPU buffers are allocated by `cudaMalloc()`.

## Quick Test

### COMCH mode

On the DPU:

```bash
./build-dpu/blue-cache -p 0000:03:00.0 -m 256 -q 4
```

On the host, push:

```bash
../examples/standalone/build-host/examples/standalone/blue-cache-host \
    -o push -p 0000:ba:00.0 -g 3 -f /tmp/test.bin -s 64
```

On the host, pull:

```bash
../examples/standalone/build-host/examples/standalone/blue-cache-host \
    -o pull -p 0000:ba:00.0 -g 3 -f /tmp/test.bin -O /tmp/test.out
```

### TCP mode (when COMCH is unavailable)

On the DPU:

```bash
./build-dpu/blue-cache -p 0000:03:00.0 -m 256 -q 4 -T
```

On the host, push:

```bash
../examples/standalone/build-host/examples/standalone/blue-cache-host \
    -o push -p 0000:ba:00.0 -g 3 -f /tmp/test.bin -s 64 -T 192.168.100.2
```

On the host, pull:

```bash
../examples/standalone/build-host/examples/standalone/blue-cache-host \
    -o pull -p 0000:ba:00.0 -g 3 -f /tmp/test.bin -T 192.168.100.2 -O /tmp/test.out
```

If push used `-i /tmp/local_input.bin`, verify:

```bash
cmp /tmp/test.out /tmp/local_input.bin
```

If push used synthetic `-s`, check the host output for the fill-pattern bytes.
