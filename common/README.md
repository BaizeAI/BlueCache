# Common Host-DPU Wire Protocol

This directory contains the shared ABI between the NIXL host plugin and the BlueField DPU agent.

## Files

- `include/dma_transfer.h` — Request/response structs, magic numbers, batch segment layout, and TCP port.

## Design Notes

The host plugin and DPU agent are written in different languages/styles (C++ with NIXL logging vs C/CUDA with `app_log`), so their control-channel implementations are kept separate. The only hard contract is the wire protocol defined in `dma_transfer.h`. Both sides must use the same version of this file.

When the plugin is patched into the NIXL source tree via `scripts/patch_nixl.sh`, this header is copied into `src/plugins/doca_dma_proxy/` so the plugin directory is self-contained.
