# Troubleshooting

Common issues when building NIXL with the DOCA DMA Proxy plugin or building the DPU agent.

## NIXL Build

### `fatal error: toml++/toml.hpp: No such file or directory`

**Symptom**

```text
In file included from ../src/plugins/telemetry/doca/doca_exporter.cpp:18:
../src/utils/common/configuration.h:38:10: fatal error: toml++/toml.hpp: No such file or directory
   38 | #include <toml++/toml.hpp>
      |          ^~~~~~~~~~~~~~~~~
compilation terminated.
```

**Cause**

NIXL 1.1.0 uses `tomlplusplus` as a required dependency. If the subproject was not automatically downloaded, or if the telemetry plugin is enabled, the include path may not be propagated correctly to `src/plugins/telemetry/doca/`.

**Solution 1: Disable telemetry plugins (recommended for plugin verification)**

Edit `src/plugins/meson.build` and comment out the telemetry subdir:

```bash
cd /path/to/nixl/source
sed -i "s/^subdir('telemetry')/# subdir('telemetry')/" src/plugins/meson.build
```

Then reconfigure and build:

```bash
meson setup build --wipe -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
```

**Solution 2: Add `tomlplusplus_dep` to the telemetry plugin**

Edit `src/plugins/telemetry/doca/meson.build` and add `tomlplusplus_dep` to the shared library dependencies:

```meson
shared_library(
    'libtelemetry_exporter_doca',
    'doca_plugin.cpp',
    'doca_exporter.cpp',
    include_directories: [nixl_inc_dirs, utils_inc_dirs],
    dependencies: [nixl_infra, absl_log_dep, doca_dep, tomlplusplus_dep],
    install: true,
    install_dir: plugin_install_dir,
    name_prefix: '',
)
```

Then reconfigure and build:

```bash
meson setup build --wipe -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
```

**Solution 3: Manually download `tomlplusplus`**

If meson did not automatically download the subproject (e.g. network issue), do it manually:

```bash
cd /path/to/nixl/source/subprojects

# Download and extract
curl -L -o tomlplusplus-3.4.0.tar.gz https://github.com/marzer/tomlplusplus/archive/v3.4.0.tar.gz
tar -zxf tomlplusplus-3.4.0.tar.gz

# Verify the directory name matches the wrap file
ls -d tomlplusplus-3.4.0
```

Then reconfigure:

```bash
cd /path/to/nixl/source
meson setup build --wipe -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
```

### `prometheus-cpp` subproject download fails

**Symptom**

```text
Git command failed: ['/usr/bin/git', '-c', 'advice.detachedHead=false', 'clone', ... 'prometheus-cpp']
```

**Cause**

The telemetry Prometheus exporter depends on `prometheus-cpp`, which meson tries to clone from GitHub. Network issues or proxy settings can cause this to fail.

**Solution**

This only affects the Prometheus telemetry exporter, not the DOCA_DMA_PROXY plugin. The safest approach is to disable telemetry:

```bash
sed -i "s/^subdir('telemetry')/# subdir('telemetry')/" src/plugins/meson.build
meson setup build --wipe -Denable_plugins=DOCA_DMA_PROXY
ninja -C build
```

Alternatively, manually download `prometheus-cpp` into `subprojects/`.

### Plugin not found at runtime

**Symptom**

NIXL application fails to load the `DOCA_DMA_PROXY` backend.

**Cause**

The shared plugin `libplugin_DOCA_DMA_PROXY.so` is not in NIXL's plugin search path.

**Solution**

Set `LD_LIBRARY_PATH` to include the plugin directory:

```bash
export LD_LIBRARY_PATH=/opt/nvidia/nvda_nixl/lib/plugins:$LD_LIBRARY_PATH
```

Or, in code:

```cpp
nixlAgent agent("my_agent", cfg);
agent.addPluginDirectory("/opt/nvidia/nvda_nixl/lib/plugins");
```

If built with `-Dstatic_plugins=DOCA_DMA_PROXY`, the plugin is linked into `libnixl.so` and no plugin directory is needed.

## DPU Agent Build

### `Could not find nvcc, please set CUDAToolkit_ROOT`

**Symptom**

Configuring the top-level CMake project on a machine without CUDA (or on the DPU) fails with:

```text
CMake Error at /usr/share/cmake/Modules/FindCUDAToolkit.cmake:675 (message):
  Could not find nvcc, please set CUDAToolkit_ROOT.
Call Stack (most recent call first):
  examples/cpp/CMakeLists.txt:8 (find_package)
```

**Cause**

The C++ examples require CUDA Toolkit because they allocate GPU memory. By default `BUILD_EXAMPLES=ON`, and the old example CMakeLists required `CUDAToolkit` unconditionally.

**Solution**

The example CMakeLists now skips gracefully when CUDA is missing. To avoid the error entirely, disable examples:

```bash
cmake .. -DBUILD_EXAMPLES=OFF -DDOCA_DIR=/opt/mellanox/doca
```

Or, if building from the `dpu-agent/` directory directly (recommended for DPU builds):

```bash
cd dpu-agent
mkdir build && cd build
cmake .. -DDOCA_DIR=/opt/mellanox/doca
make dpu_dma_copy
```

### `NIXL installation not found`

**Symptom**

```text
NIXL installation not found. DPU agent requires NIXL. Set NIXL_ROOT or disable BUILD_DPU_AGENT.
```

**Cause**

The DPU agent links against NIXL storage backends and cannot find `nixl.h`, `libnixl.so`, or `libnixl_build.so`.

**Solution**

Install NIXL first, then point `NIXL_ROOT` to the installation prefix:

```bash
cmake .. -DNIXL_ROOT=/opt/nvidia/nvda_nixl
```

If NIXL was installed to a custom location, make sure both `lib/` and `include/` are under `NIXL_ROOT`.

### `doca_dma.h` not found

**Cause**

DOCA SDK is not installed or `DOCA_DIR` is incorrect.

**Solution**

```bash
cmake .. -DDOCA_DIR=/opt/mellanox/doca
```

Verify that `/opt/mellanox/doca/include/doca_dma.h` exists.

## Runtime

### `Memory range isn't aligned to 64B`

**Cause**

DOCA DMA prefers 64-byte aligned buffers. This is usually a performance warning, not a fatal error.

**Solution**

Ensure GPU buffers are allocated with `cudaMalloc()` and the DPU staging buffer size is aligned. The DPU agent already aligns its staging buffer to 4096 bytes.

### COMCH connection fails but TCP works

**Cause**

DOCA Communication Channel requires correct net representor configuration on the DPU.

**Solution**

Use TCP mode as a fallback while debugging Comch representor setup:

```bash
# DPU
./dpu_dma_copy -p 0000:03:00.0 -m 256 -q 4 -T

# Host
./gpu_dma_copy -o push -p 0000:ba:00.0 -g 0 -f /tmp/test.bin -s 64 -T <DPU_IP>
```
