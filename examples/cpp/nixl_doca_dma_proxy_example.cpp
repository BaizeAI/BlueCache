/*
 * SPDX-FileCopyrightText: Copyright (c) 2025-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cuda_runtime.h>
#include <iostream>
#include <cstring>
#include <string>

#include "nixl.h"

#define CUDA_CHECK(call)                                                       \
    do {                                                                       \
        cudaError_t err = call;                                                \
        if (err != cudaSuccess) {                                              \
            std::cerr << "CUDA error at " << __FILE__ << ":" << __LINE__      \
                      << " " << cudaGetErrorString(err) << std::endl;          \
            return 1;                                                          \
        }                                                                      \
    } while (0)

int main(int argc, char **argv) {
    std::string agent_name("doca_dma_proxy_example");
    std::string host_pci = (argc > 1) ? argv[1] : "0000:ba:00.0";
    std::string dpu_path = (argc > 2) ? argv[2] : "/tmp/dpu_object.bin";
    int gpu_id = 0;
    size_t size = 64 * 1024 * 1024; // 64 MiB

    std::cout << "NIXL DOCA DMA Proxy Example" << std::endl;
    std::cout << "  host_pci : " << host_pci << std::endl;
    std::cout << "  dpu_path : " << dpu_path << std::endl;
    std::cout << "  size     : " << size << " bytes" << std::endl;

    nixlAgentConfig cfg;
    cfg.useProgThread = true;
    nixlAgent agent(agent_name, cfg);

    nixl_b_params_t params;
    params["host_pci"] = host_pci;
    params["gpu_id"] = std::to_string(gpu_id);
    params["ctrl_mode"] = "auto";

    nixlBackendH *backend = nullptr;
    nixl_status_t status = agent.createBackend("DOCA_DMA_PROXY", params, backend);
    if (status != NIXL_SUCCESS) {
        std::cerr << "Failed to create DOCA_DMA_PROXY backend: "
                  << nixlEnumStrings::statusStr(status) << std::endl;
        return 1;
    }
    std::cout << "[OK] Created DOCA_DMA_PROXY backend" << std::endl;

    nixl_opt_args_t opt_args;
    opt_args.backends.push_back(backend);

    // Allocate and register GPU memory.
    void *gpu_buf = nullptr;
    CUDA_CHECK(cudaMalloc(&gpu_buf, size));
    CUDA_CHECK(cudaMemset(gpu_buf, 0x5a, size));

    nixlBlobDesc gpu_desc;
    gpu_desc.addr = reinterpret_cast<uintptr_t>(gpu_buf);
    gpu_desc.len = size;
    gpu_desc.devId = gpu_id;

    nixl_reg_dlist_t gpu_reg(VRAM_SEG);
    gpu_reg.addDesc(gpu_desc);
    status = agent.registerMem(gpu_reg, &opt_args);
    if (status != NIXL_SUCCESS) {
        std::cerr << "Failed to register GPU memory: "
                  << nixlEnumStrings::statusStr(status) << std::endl;
        return 1;
    }
    std::cout << "[OK] Registered GPU memory" << std::endl;

    // Register a DPU-resident object.
    nixlBlobDesc obj_desc;
    obj_desc.metaInfo = dpu_path;
    obj_desc.devId = 0;

    nixl_reg_dlist_t obj_reg(OBJ_SEG);
    obj_reg.addDesc(obj_desc);
    status = agent.registerMem(obj_reg, &opt_args);
    if (status != NIXL_SUCCESS) {
        std::cerr << "Failed to register DPU object: "
                  << nixlEnumStrings::statusStr(status) << std::endl;
        return 1;
    }
    std::cout << "[OK] Registered DPU object" << std::endl;

    // Push GPU memory -> DPU object.
    nixl_xfer_dlist_t src_xfer(VRAM_SEG);
    src_xfer.addDesc(nixlBasicDesc(reinterpret_cast<uintptr_t>(gpu_buf), size, gpu_id));

    nixl_xfer_dlist_t dst_xfer(OBJ_SEG);
    dst_xfer.addDesc(nixlBasicDesc(0, size, 0));

    nixlXferReqH *req = nullptr;
    status = agent.createXferReq(NIXL_WRITE, src_xfer, dst_xfer, agent_name, req, &opt_args);
    if (status != NIXL_SUCCESS) {
        std::cerr << "Failed to create transfer request: "
                  << nixlEnumStrings::statusStr(status) << std::endl;
        return 1;
    }

    status = agent.postXferReq(req);
    if (status != NIXL_SUCCESS && status != NIXL_IN_PROG) {
        std::cerr << "Failed to post transfer request: "
                  << nixlEnumStrings::statusStr(status) << std::endl;
        return 1;
    }

    do {
        status = agent.getXferStatus(req);
    } while (status == NIXL_IN_PROG);

    if (status != NIXL_SUCCESS) {
        std::cerr << "Transfer failed: " << nixlEnumStrings::statusStr(status) << std::endl;
        return 1;
    }

    std::cout << "[OK] GPU -> DPU transfer completed" << std::endl;

    agent.releaseXferReq(req);
    agent.deregisterMem(gpu_reg, &opt_args);
    agent.deregisterMem(obj_reg, &opt_args);
    cudaFree(gpu_buf);

    return 0;
}
