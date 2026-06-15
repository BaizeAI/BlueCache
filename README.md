# NIXL DOCA DMA Proxy

High-throughput, CPU-bypass data movement between Host GPU memory and BlueField DPU memory/storage, exposed as a NIXL backend plugin.

This repository is the upstream home for:

1. **`nixl-plugin/`** — The `DOCA_DMA_PROXY` NIXL backend plugin. It is contributed to the NIXL project via a patch script (and eventually a PR).
2. **`dpu-agent/`** — The proxy service that runs on the BlueField DPU ARM cores.
3. **`examples/`** — Reference applications, including an LMCache KV-cache offload scenario.
4. **`docs/`** — Architecture and integration documentation.

## Use Case: LMCache KV-Cache Offload

One key application of this backend is **offloading LLM KV caches from GPU memory to DPU-attached storage** without Host CPU involvement.

In an LMCache + vLLM deployment:

- vLLM keeps hot KV tensors in GPU HBM.
- When the cache tier needs to evict or persist tensors, LMCache hands the GPU buffer to NIXL through the `DOCA_DMA_PROXY` backend.
- The plugin exports the GPU buffer via DOCA DMA and sends a batched control request to the DPU agent.
- The DPU agent imports the GPU mmap, runs DOCA DMA into its staging buffer, and writes data to local storage via its POSIX backend.
- On a cache miss, the DPU agent reads the data back from storage and DMAs it directly into the GPU.

This offloads both the data movement and storage I/O to the BlueField DPU, leaving the Host CPU and memory subsystem free for inference.

The reference integration is provided under [`examples/lmcache/`](examples/lmcache/):

- `lmcache_integration.patch` — Patches required on top of LMCache v0.4.3.
- `lmcache-config.yaml` — Sample LMCache configuration for the `DOCA_DMA_PROXY` backend.

See [`examples/lmcache/README.md`](examples/lmcache/README.md) for the full setup and tuning guide.

## Repository Layout

```text
.
├── common/              # Shared host-DPU control channel + wire protocol
├── nixl-plugin/         # NIXL backend plugin source (patch into NIXL)
├── dpu-agent/           # BlueField DPU proxy service
├── examples/
│   ├── cpp/             # NIXL C++ example
│   ├── python/          # NIXL Python example
│   ├── standalone/      # Standalone host test tool (no NIXL required)
│   └── lmcache/         # KV-cache offload reference architecture
├── scripts/             # patch_nixl.sh, build helpers
└── docs/                # Architecture and integration docs
```

## Quick Start

### 1. Build the DPU Agent

On the BlueField DPU:

```bash
# Ensure NIXL is installed (the DPU agent uses NIXL storage backends)
export NIXL_ROOT=/opt/nvidia/nvda_nixl
export DOCA_DIR=/opt/mellanox/doca

mkdir build && cd build
cmake .. -DBUILD_EXAMPLES=OFF
make -j$(nproc) dpu_dma_copy
```

Run the agent:

```bash
./dpu-agent/dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4
```

Use `-T` to switch from DOCA Comch to TCP control mode.

### 2. Patch NIXL with the Plugin

On the host (where you build NIXL):

```bash
./scripts/patch_nixl.sh /path/to/nixl/source

cd /path/to/nixl/source
meson setup build -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
```

The script copies `nixl-plugin/` into the NIXL source tree and patches the build files.

> **Note**: This plugin has been verified against **NIXL v1.1.0**. Other NIXL versions may require API or build-system adjustments and have not been tested.

### 3. Use the Backend from NIXL

```cpp
nixl_b_params_t params;
params["host_pci"] = "0000:ba:00.0";
params["gpu_id"]   = "0";

nixlBackendInitParams init;
init.localAgent = "host_agent";
init.type = "DOCA_DMA_PROXY";
init.customParams = &params;

nixlBackendEngine *engine = new nixlDocaDmaProxyEngine(&init);
```

See [`examples/cpp/`](examples/cpp/) for a NIXL C++ example, [`examples/python/`](examples/python/) for a NIXL Python end-to-end test, and [`examples/standalone/`](examples/standalone/) for a standalone host test tool that does not require NIXL. Architecture details are in [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).

### 4. Quick Test with Python

After the DPU agent and NIXL plugin are built:

```bash
# On DPU
./dpu-agent/dpu_dma_copy -p 0000:03:00.0 -m 2048 -q 64 -b posix -w 1 -s 64 -T

# On Host
export NIXL_PLUGIN_DIR=/opt/nvidia/nvda_nixl/lib/plugins
python3 examples/python/nixl_doca_dma_proxy_example.py \
    -o push -p 0000:ba:00.0 -f /data/test_obj -s 64 -g 0 \
    -d 10.75.70.125 -m tcp
```

See [`examples/python/README.md`](examples/python/README.md) for the full push/pull examples.

## Documentation

- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — Host plugin, DPU agent, control plane, and data plane design.
- [`docs/LMCache_INTEGRATION.md`](docs/LMCache_INTEGRATION.md) — KV-cache offload reference architecture.
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — Build, test, and NIXL upstreaming workflow.

Common build and runtime issues are covered in the **Troubleshooting** section below.

## Troubleshooting

### NIXL build fails with `fatal error: toml++/toml.hpp: No such file or directory`

NIXL 1.1.0 uses `tomlplusplus` as a required dependency. If the telemetry plugin is enabled, the include path may not be propagated correctly.

Disable telemetry plugins before building:

```bash
cd /path/to/nixl/source
sed -i "s/^subdir('telemetry')/# subdir('telemetry')/" src/plugins/meson.build

meson setup build --wipe -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
```

### `Could not find nvcc, please set CUDAToolkit_ROOT`

The C++ examples require CUDA Toolkit. On a machine without CUDA, disable examples:

```bash
export DOCA_DIR=/opt/mellanox/doca
export NIXL_ROOT=/opt/nvidia/nvda_nixl
cmake .. -DBUILD_EXAMPLES=OFF
make dpu_dma_copy
```

Or build the DPU agent directly from the `dpu-agent/` directory:

```bash
cd dpu-agent
mkdir build && cd build
cmake ..
make dpu_dma_copy
```

### `DOCA_DMA_PROXY` plugin not found at runtime

Set the plugin search path:

```bash
export LD_LIBRARY_PATH=/opt/nvidia/nvda_nixl/lib/plugins:$LD_LIBRARY_PATH
```

Or in Python/C++ code:

```python
agent.add_plugin_directory("/opt/nvidia/nvda_nixl/lib/plugins")
```

If NIXL was built with `-Dstatic_plugins=DOCA_DMA_PROXY`, the plugin is linked into `libnixl.so` and no search path is needed.

### `doca_dma.h` not found

DOCA SDK is not installed or `DOCA_DIR` is incorrect:

```bash
cmake .. -DDOCA_DIR=/opt/mellanox/doca
```

Verify that `/opt/mellanox/doca/include/doca_dma.h` exists.

## License

Apache-2.0. See [`LICENSE`](LICENSE).
