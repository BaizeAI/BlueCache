/*
 * SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef NIXL_SRC_PLUGINS_DOCA_DMA_PROXY_DOCA_DMA_PROXY_BACKEND_H
#define NIXL_SRC_PLUGINS_DOCA_DMA_PROXY_DOCA_DMA_PROXY_BACKEND_H

#define DOCA_DMA_PROXY_PLUGIN_VERSION "0.7.0"

#include <string>
#include <thread>
#include <mutex>
#include <atomic>
#include <vector>
#include <cstdint>
#include <cstring>
#include <unordered_set>
#include <optional>

#include "backend/backend_engine.h"

extern "C" {
#include "dma_transfer.h"
}

// Forward declarations for C structs
struct ctrl_channel;
struct doca_dev;
struct doca_mmap;

class nixlDocaDmaProxyMD : public nixlBackendMD {
public:
    struct doca_mmap* mmap;
    std::vector<uint8_t> exportDesc;
    void* gpuPtr;
    size_t len;
    int gpuId;

    nixlDocaDmaProxyMD(struct doca_mmap *m,
                       const void *desc,
                       size_t descLen,
                       void *ptr,
                       size_t l,
                       int g)
        : nixlBackendMD(false),
          mmap(m),
          exportDesc(static_cast<const uint8_t *>(desc),
                     static_cast<const uint8_t *>(desc) + descLen),
          gpuPtr(ptr),
          len(l),
          gpuId(g) {}
};

class nixlDocaDmaProxyFileMD : public nixlBackendMD {
public:
    std::string path;
    size_t size;

    nixlDocaDmaProxyFileMD(const std::string &p, size_t s)
        : nixlBackendMD(false),
          path(p),
          size(s) {}
};

class nixlDocaDmaProxyReqH : public nixlBackendReqH {
public:
    enum State { PREPARED, IN_PROGRESS, COMPLETED, ERROR };

    struct Segment {
        uint64_t remoteAddr;
        size_t xferLen;
        std::string dpuPath;
        std::vector<uint8_t> exportDesc;
    };

    nixl_xfer_op_t operation;
    std::vector<Segment> segments;
    std::string hostPci;

    std::atomic<State> state;
    std::thread worker;
    int errorCode;
    dma_transfer_response_t response;

    nixlDocaDmaProxyReqH(const nixl_xfer_op_t &op, const std::string &host_pci)
        : operation(op),
          hostPci(host_pci),
          state(PREPARED),
          errorCode(0) {
        std::memset(&response, 0, sizeof(response));
    }

    void addSegment(uint64_t raddr, size_t xlen, const std::string& path,
                    const std::vector<uint8_t>& desc) {
        segments.push_back({raddr, xlen, path, desc});
    }

    ~nixlDocaDmaProxyReqH() {
        if (worker.joinable()) worker.join();
    }

    void executeTransfer(struct ctrl_channel* ch,
                         struct doca_dev* dev);
};

class nixlDocaDmaProxyEngine : public nixlBackendEngine {
public:
    explicit nixlDocaDmaProxyEngine(const nixlBackendInitParams *init_params);
    ~nixlDocaDmaProxyEngine();

    bool supportsRemote() const override { return false; }
    bool supportsLocal() const override { return true; }
    bool supportsNotif() const override { return false; }

    nixl_mem_list_t getSupportedMems() const override {
        return {VRAM_SEG, OBJ_SEG};
    }

    nixl_status_t queryMem(const nixl_reg_dlist_t& descs,
                           std::vector<nixl_query_resp_t>& resp) const override;

    nixl_status_t registerMem(const nixlBlobDesc& mem,
                              const nixl_mem_t& nixl_mem,
                              nixlBackendMD*& out) override;

    nixl_status_t deregisterMem(nixlBackendMD* meta) override;

    nixl_status_t connect(const std::string& remote_agent) override;
    nixl_status_t disconnect(const std::string& remote_agent) override;

    nixl_status_t unloadMD(nixlBackendMD* input) override {
        return NIXL_SUCCESS;
    }
    nixl_status_t loadLocalMD(nixlBackendMD* in, nixlBackendMD*& out) override {
        out = in;
        return NIXL_SUCCESS;
    }

    nixl_status_t getPublicData(const nixlBackendMD* meta, std::string& str) const override;
    nixl_status_t getConnInfo(std::string& str) const override;
    nixl_status_t loadRemoteConnInfo(const std::string& remote_agent,
                                     const std::string& remote_conn_info) override;

    nixl_status_t prepXfer(const nixl_xfer_op_t& operation,
                           const nixl_meta_dlist_t& local,
                           const nixl_meta_dlist_t& remote,
                           const std::string& remote_agent,
                           nixlBackendReqH*& handle,
                           const nixl_opt_b_args_t* opt_args = nullptr) const override;

    nixl_status_t postXfer(const nixl_xfer_op_t& operation,
                           const nixl_meta_dlist_t& local,
                           const nixl_meta_dlist_t& remote,
                           const std::string& remote_agent,
                           nixlBackendReqH*& handle,
                           const nixl_opt_b_args_t* opt_args = nullptr) const override;

    nixl_status_t checkXfer(nixlBackendReqH* handle) const override;
    nixl_status_t releaseReqH(nixlBackendReqH* handle) const override;

private:
    mutable std::mutex mutex_;
    std::string hostPci_;
    std::string serviceName_;
    int gpuId_;

    mutable std::unordered_set<std::string> knownKeys_;

    struct ctrl_channel* ch_;
    struct doca_dev* dev_;
};

#endif
