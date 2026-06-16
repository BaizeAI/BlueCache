/*
 * SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "blue_cache_backend.h"
#include "backend/backend_plugin.h"

using blue_cache_plugin_t = nixlBackendPluginCreator<nixlBlueCacheEngine>;

#ifdef STATIC_PLUGIN_BLUE_CACHE
// Static plugin entry point
nixlBackendPlugin*
createStaticBlueCachePlugin() {
    return blue_cache_plugin_t::create(NIXL_PLUGIN_API_VERSION,
                                           "BLUE_CACHE",
                                           BLUE_CACHE_PLUGIN_VERSION,
                                           {},
                                           {VRAM_SEG, OBJ_SEG});
}
#else
// Dynamic plugin entry points
extern "C" NIXL_PLUGIN_EXPORT nixlBackendPlugin*
nixl_plugin_init() {
    return blue_cache_plugin_t::create(NIXL_PLUGIN_API_VERSION,
                                           "BLUE_CACHE",
                                           BLUE_CACHE_PLUGIN_VERSION,
                                           {},
                                           {VRAM_SEG, OBJ_SEG});
}

extern "C" NIXL_PLUGIN_EXPORT void
nixl_plugin_fini() {
    // Cleanup if needed
}
#endif
