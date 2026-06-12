/*
 * SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef NIXL_SRC_PLUGINS_DOCA_DMA_PROXY_DOCA_DEVICE_UTILS_H
#define NIXL_SRC_PLUGINS_DOCA_DMA_PROXY_DOCA_DEVICE_UTILS_H

#include <stdbool.h>

#include <doca_dev.h>
#include <doca_error.h>

#ifdef __cplusplus
extern "C" {
#endif

doca_error_t open_dma_device_by_pci(const char *pci_addr, struct doca_dev **dev);
doca_error_t open_dma_device_with_net_representor_by_pci(const char *pci_addr, struct doca_dev **dev);
doca_error_t open_comch_device_by_pci(const char *pci_addr, bool server_mode, struct doca_dev **dev);
void print_doca_dma_devices(void);

doca_error_t open_dev_rep_auto(struct doca_dev *local, struct doca_dev_rep **out_rep);
doca_error_t open_dev_rep_by_pci(struct doca_dev *local,
                                 const char *rep_pci_addr,
                                 struct doca_dev_rep **out_rep);

#ifdef __cplusplus
}
#endif

#endif // NIXL_SRC_PLUGINS_DOCA_DMA_PROXY_DOCA_DEVICE_UTILS_H
