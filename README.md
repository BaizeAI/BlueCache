# NIXL DOCA DMA Proxy

High-throughput, CPU-bypass data movement between Host GPU memory and BlueField DPU memory/storage, exposed as a NIXL backend plugin.

This repository is the upstream home for:

1. **`nixl-plugin/`** — The `DOCA_DMA_PROXY` NIXL backend plugin. It is contributed to the NIXL project via a patch script (and eventually a PR).
2. **`dpu-agent/`** — The proxy service that runs on the BlueField DPU ARM cores.
3. **`examples/`** — Reference applications, including an LMCache KV-cache offload scenario.
4. **`docs/`** — Architecture and integration documentation.

## Use Case: LMCache KV-Cache Offload

One key application of this backend is **offloading LLM KV caches from GPU memory to DPU-attached storage** without Host CPU involvement. In an LMCache deployment:

- The host LLM engine keeps hot KV tensors in GPU HBM.
- When a cache tier needs to evict or persist tensors, LMCache uses NIXL with the `DOCA_DMA_PROXY` backend.
- The plugin exports the GPU buffer via DOCA DMA and sends a control request to the DPU agent.
- The DPU agent performs the actual DMA and writes data to local POSIX files or object storage via its own NIXL backends.

This gives a fast, software-transparent offload path that leverages the DPU's ability to move data across the PCIe complex.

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
- [`docs/TROUBLESHOOTING.md`](docs/TROUBLESHOOTING.md) — Common build and runtime issues.
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — Build, test, and NIXL upstreaming workflow.

## License

Apache-2.0. See [`LICENSE`](LICENSE).
