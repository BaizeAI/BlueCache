# DPU Agent (`dpu_dma_copy`)

The `dpu_dma_copy` executable is the BlueField DPU agent. It runs on the DPU and executes DOCA DMA operations requested by the host. The matching host-side test client is in [`examples/standalone/`](../examples/standalone/).

For a full project overview, see the [root README](../README.md).

## Overview

`dpu_dma_copy` runs on the BlueField DPU and provides a simple request/response service for GPU↔DPU DMA transfers:

- **Push**: Host GPU → file on the DPU
- **Pull**: File on the DPU → Host GPU

Control plane:

- **COMCH mode** (default): uses DOCA Comch; no routable DPU IP required.
- **TCP mode** (`-T`): fallback using plain TCP socket on port `18517`.

Data plane uses DOCA DMA with `doca_mmap_export_pci()` / `doca_mmap_create_from_export()`.

## Design

The DPU agent provides the core pieces needed for host-driven DMA:

- One persistent staging buffer allocated at startup and reused across transfers.
- Chunked DMA pipeline so a single transfer does not have to fit in one task.
- Control-plane abstraction (`ctrl_channel`) supporting both COMCH and TCP backends.
- Shared control-plane utilities (`app_log`, `ctrl_channel`, `comch_ctrl`, `doca_device_utils`) in [`common/`](../common/).

Transfer flow:

1. Host allocates a GPU buffer.
2. Host exports the GPU memory via the host-side BlueField PCI function.
3. Host sends the request over COMCH/TCP, including the target file path, remote address, and export descriptor.
4. DPU imports the remote mmap.
5. DPU runs chunked DMA.
6. For `push`, chunks are written to the DPU-local file.
7. For `pull`, chunks are read from the DPU-local file into the staging buffer and then DMA'd to the host GPU.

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
│   ├── dpu_dma_copy.c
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
- DPU-side DMA PCI function visible, e.g. `0000:03:00.0`

## Build

### Host standalone test tool

The host test tool is in [`examples/standalone/`](../examples/standalone/):

```bash
cd ../examples/standalone
chmod +x scripts/build_host.sh
./scripts/build_host.sh
```

Output:

```bash
examples/standalone/build-host/examples/standalone/gpu_dma_copy
```

### DPU agent

```bash
chmod +x scripts/build_dpu.sh
./scripts/build_dpu.sh
```

Output:

```bash
build-dpu/dpu_dma_copy
```

Or build only the DPU agent from the project root:

```bash
cd /path/to/BlueCache
mkdir -p build && cd build
cmake .. -DBUILD_EXAMPLES=OFF -DDOCA_DIR=/opt/mellanox/doca
make dpu_dma_copy
```

## Run

### 1. Start the DPU service

COMCH mode (default):

```bash
./build-dpu/dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4
```

TCP mode (fallback):

```bash
./build-dpu/dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4 -T
```

DPU options:

- `-p`: DPU-side DMA PCI address
- `-m`: DPU staging buffer size in MiB
- `-c`: Single DMA chunk size in MiB (auto-selected by default)
- `-q`: Concurrent DMA task count (default `4`)
- `-r`: DPU-side representor PCI address (auto-selected by default, COMCH only)
- `-S`: Comch service name (default `gpu_dpu_dma_copy`, COMCH only)
- `-T`: Use TCP control plane instead of COMCH

On startup the service prints the available DMA device, staging buffer size, maximum task size, and the effective chunk size / queue depth.

### 2. Host GPU → DPU file

COMCH mode:

```bash
../examples/standalone/build-host/examples/standalone/gpu_dma_copy \
    -o push -p 0000:ba:00.0 -g 3 -f /tmp/on_dpu.bin -s 256
```

TCP mode:

```bash
../examples/standalone/build-host/examples/standalone/gpu_dma_copy \
    -o push -p 0000:ba:00.0 -g 3 -f /tmp/on_dpu.bin -s 256 -T <DPU_IP>
```

Host options:

- `-o push/pull`: transfer direction
- `-p`: host-side BlueField PCI address
- `-g`: GPU ID
- `-f`: target/source file path on the DPU
- `-s`: allocate a synthetic GPU buffer of the given size in MiB
- `-i`: copy a local file into GPU memory before pushing
- `-O`: write pulled GPU data to a local file
- `-b`: fill pattern byte (default `0x5a`)
- `-S`: Comch service name (COMCH only)
- `-T <DPU_IP>`: use TCP control plane and connect to this DPU IP

### 3. DPU file → Host GPU

COMCH mode:

```bash
../examples/standalone/build-host/examples/standalone/gpu_dma_copy \
    -o pull -p 0000:ba:00.0 -g 3 -f /tmp/on_dpu.bin -O /tmp/from_gpu.bin
```

TCP mode:

```bash
../examples/standalone/build-host/examples/standalone/gpu_dma_copy \
    -o pull -p 0000:ba:00.0 -g 3 -f /tmp/on_dpu.bin -T <DPU_IP> -O /tmp/from_gpu.bin
```

## Performance Notes

The DPU and host report different throughput numbers:

- DPU prints DMA time and DMA bandwidth.
- Host prints end-to-end time and end-to-end bandwidth.

They usually differ because the host number includes control-message round trips, DPU file I/O, and staging-buffer chunk pipelining. The DPU `dma_bandwidth_gbps` is the closest to raw PCIe DMA bandwidth.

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

The control plane only carries small messages: direction, file path, remote address, export descriptor, and status responses. Bulk data always uses DOCA DMA, not the control channel.

- **COMCH mode**: uses DOCA Comch; does not require a routable DPU IP, but relies on correct net representor configuration on the DPU.
- **TCP mode**: uses a plain TCP socket on port `18517`; requires the host to reach the DPU management IP. Use this when COMCH is unavailable.

### Staging buffer reuse

Re-allocating and registering a large local buffer on the DPU for every transfer inflates end-to-end latency. The DPU agent registers one staging buffer at startup and reuses it.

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
./build-dpu/dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4
```

On the host, push:

```bash
../examples/standalone/build-host/examples/standalone/gpu_dma_copy \
    -o push -p 0000:ba:00.0 -g 3 -f /tmp/test.bin -s 64
```

On the host, pull:

```bash
../examples/standalone/build-host/examples/standalone/gpu_dma_copy \
    -o pull -p 0000:ba:00.0 -g 3 -f /tmp/test.bin -O /tmp/test.out
```

### TCP mode (when COMCH is unavailable)

On the DPU:

```bash
./build-dpu/dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4 -T
```

On the host, push:

```bash
../examples/standalone/build-host/examples/standalone/gpu_dma_copy \
    -o push -p 0000:ba:00.0 -g 3 -f /tmp/test.bin -s 64 -T 192.168.100.2
```

On the host, pull:

```bash
../examples/standalone/build-host/examples/standalone/gpu_dma_copy \
    -o pull -p 0000:ba:00.0 -g 3 -f /tmp/test.bin -T 192.168.100.2 -O /tmp/test.out
```

If push used `-i /tmp/local_input.bin`, verify:

```bash
cmp /tmp/test.out /tmp/local_input.bin
```

If push used synthetic `-s`, check the host output for the fill-pattern bytes.
