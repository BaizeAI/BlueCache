/*
 * SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "doca_dma_proxy_backend.h"
#include "backend/backend_plugin.h"

using doca_dma_proxy_plugin_t = nixlBackendPluginCreator<nixlDocaDmaProxyEngine>;

#ifdef STATIC_PLUGIN_DOCA_DMA_PROXY
// Static plugin entry point
nixlBackendPlugin*
createStaticDocaDmaProxyPlugin() {
    return doca_dma_proxy_plugin_t::create(NIXL_PLUGIN_API_VERSION,
                                           "DOCA_DMA_PROXY",
                                           DOCA_DMA_PROXY_PLUGIN_VERSION,
                                           {},
                                           {VRAM_SEG, OBJ_SEG});
}
#else
// Dynamic plugin entry points
extern "C" NIXL_PLUGIN_EXPORT nixlBackendPlugin*
nixl_plugin_init() {
    return doca_dma_proxy_plugin_t::create(NIXL_PLUGIN_API_VERSION,
                                           "DOCA_DMA_PROXY",
                                           DOCA_DMA_PROXY_PLUGIN_VERSION,
                                           {},
                                           {VRAM_SEG, OBJ_SEG});
}

extern "C" NIXL_PLUGIN_EXPORT void
nixl_plugin_fini() {
    // Cleanup if needed
}
#endif
