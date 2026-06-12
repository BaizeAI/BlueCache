/*
 * SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "doca_dma_proxy_backend.h"
#include "common/nixl_log.h"
#include <cuda_runtime.h>
#include <doca_mmap.h>
#include <doca_error.h>
#include <iostream>
#include <stdexcept>
#include <cstdio>
#include <ctime>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <optional>
#include <sstream>
#include <vector>

extern "C" {
#include "ctrl_channel.h"
#include "doca_device_utils.h"
}


#define DEFAULT_SERVICE_NAME "gpu_dpu_dma_copy"
#define DEFAULT_TCP_PORT 18517


struct HostEndpointCandidate {
    std::string pci_addr;
    std::string dpu_host;
    std::optional<uint16_t> port;
};

static void cudaCheck(cudaError_t err, const char* file, int line) {
    if (err != cudaSuccess) {
        NIXL_ERROR << "[DocaDmaProxy] CUDA error at " << file << ":" << line
                  << ": " << cudaGetErrorString(err);
        throw std::runtime_error("CUDA error");
    }
}
#define CUDA_CHECK(call) cudaCheck((call), __FILE__, __LINE__)

static std::string trimCopy(std::string value) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

static std::string normalizePciAddr(std::string value) {
    value = trimCopy(std::move(value));
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    if (value.empty()) {
        return value;
    }
    if (value.find('.') == std::string::npos) {
        return value;
    }
    if (std::count(value.begin(), value.end(), ':') == 1) {
        return "0000:" + value;
    }
    if (std::count(value.begin(), value.end(), ':') == 2) {
        size_t first_colon = value.find(':');
        if (first_colon != std::string::npos && first_colon > 4) {
            value = value.substr(first_colon - 4);
        }
    }
    return value;
}

static std::optional<uint16_t> parseEndpointPort(const std::string& raw_port) {
    if (raw_port.empty()) {
        return std::nullopt;
    }
    try {
        unsigned long parsed = std::stoul(raw_port);
        if (parsed > std::numeric_limits<uint16_t>::max()) {
            return std::nullopt;
        }
        return static_cast<uint16_t>(parsed);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

static HostEndpointCandidate parseHostEndpointToken(const std::string& token) {
    HostEndpointCandidate candidate;
    std::string trimmed = trimCopy(token);
    size_t at_pos = trimmed.find('@');
    std::string pci_part = trimmed.substr(0, at_pos);
    candidate.pci_addr = normalizePciAddr(pci_part);
    if (at_pos == std::string::npos) {
        return candidate;
    }

    std::string endpoint_part = trimCopy(trimmed.substr(at_pos + 1));
    if (endpoint_part.empty()) {
        return candidate;
    }

    size_t colon_pos = endpoint_part.rfind(':');
    if (colon_pos == std::string::npos) {
        candidate.dpu_host = trimCopy(endpoint_part);
        return candidate;
    }

    candidate.dpu_host = trimCopy(endpoint_part.substr(0, colon_pos));
    std::string port_part = trimCopy(endpoint_part.substr(colon_pos + 1));
    candidate.port = parseEndpointPort(port_part);
    return candidate;
}

static std::vector<HostEndpointCandidate> splitHostEndpointCandidates(
    const std::string& raw) {
    std::vector<HostEndpointCandidate> out;
    std::stringstream ss(raw);
    std::string item;
    while (std::getline(ss, item, ',')) {
        HostEndpointCandidate candidate = parseHostEndpointToken(item);
        if (!candidate.pci_addr.empty()) {
            out.push_back(std::move(candidate));
        }
    }
    return out;
}

static std::string getGpuPciAddrFromCudaRuntime(int gpu_id) {
    char pci_bus_id[32] = {0};
    cudaError_t err = cudaDeviceGetPCIBusId(pci_bus_id, sizeof(pci_bus_id), gpu_id);
    if (err != cudaSuccess) {
        return "";
    }
    return normalizePciAddr(std::string(pci_bus_id));
}

static std::string getGpuPciAddrFromNvidiaSmi(int gpu_id) {
    std::string command =
        "nvidia-smi --query-gpu=pci.bus_id --format=csv,noheader -i " +
        std::to_string(gpu_id) + " 2>/dev/null";
    std::FILE* pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
        return "";
    }

    char buffer[256];
    std::string line;
    if (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        line = buffer;
    }
    pclose(pipe);
    return normalizePciAddr(line);
}

static std::string getGpuPciAddrFromSysfs(int gpu_id) {
    std::error_code ec;
    std::filesystem::path drm_device =
        std::filesystem::path("/sys/class/drm") /
        ("card" + std::to_string(gpu_id)) / "device";
    if (!std::filesystem::exists(drm_device, ec)) {
        return "";
    }

    std::filesystem::path resolved = std::filesystem::canonical(drm_device, ec);
    if (ec) {
        return "";
    }

    return normalizePciAddr(resolved.filename().string());
}

static std::string getGpuPciAddr(int gpu_id) {
    std::string gpu_pci = getGpuPciAddrFromCudaRuntime(gpu_id);
    if (!gpu_pci.empty()) {
        return gpu_pci;
    }

    gpu_pci = getGpuPciAddrFromNvidiaSmi(gpu_id);
    if (!gpu_pci.empty()) {
        return gpu_pci;
    }

    return getGpuPciAddrFromSysfs(gpu_id);
}

static std::vector<std::string> buildPciAncestry(const std::string& pci_addr) {
    std::vector<std::string> out;
    if (pci_addr.empty()) {
        return out;
    }

    std::error_code ec;
    std::filesystem::path sysfs_path =
        std::filesystem::path("/sys/bus/pci/devices") / pci_addr;
    if (!std::filesystem::exists(sysfs_path, ec)) {
        return out;
    }

    std::filesystem::path current = std::filesystem::canonical(sysfs_path, ec);
    if (ec) {
        return out;
    }

    while (!current.empty()) {
        auto name = current.filename().string();
        if (!name.empty()) {
            out.push_back(name);
        }
        if (current == current.root_path() || current == "/sys/devices") {
            break;
        }
        current = current.parent_path();
    }
    std::reverse(out.begin(), out.end());
    return out;
}

static size_t findCommonPrefixDepth(
    const std::vector<std::string>& gpu_ancestry,
    const std::vector<std::string>& candidate_ancestry) {
    size_t max_prefix = std::min(gpu_ancestry.size(), candidate_ancestry.size());
    size_t depth = 0;
    while (depth < max_prefix && gpu_ancestry[depth] == candidate_ancestry[depth]) {
        ++depth;
    }
    return depth;
}

static int computePciTreeDistance(
    const std::vector<std::string>& gpu_ancestry,
    const std::vector<std::string>& candidate_ancestry) {
    if (gpu_ancestry.empty() || candidate_ancestry.empty()) {
        return std::numeric_limits<int>::max();
    }

    size_t lca_depth = findCommonPrefixDepth(gpu_ancestry, candidate_ancestry);
    if (lca_depth == 0) {
        return std::numeric_limits<int>::max();
    }

    size_t distance =
        (gpu_ancestry.size() - lca_depth) + (candidate_ancestry.size() - lca_depth);
    if (distance > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return std::numeric_limits<int>::max();
    }
    return static_cast<int>(distance);
}

static HostEndpointCandidate selectBestHostEndpoint(
    const std::vector<HostEndpointCandidate>& candidates,
    int gpu_id) {
    if (candidates.empty()) {
        return {};
    }
    if (candidates.size() == 1) {
        return candidates.front();
    }

    std::string gpu_pci = getGpuPciAddr(gpu_id);
    if (gpu_pci.empty()) {
        NIXL_DEBUG << "[DocaDmaProxy] Unable to resolve GPU " << gpu_id
                  << " PCI bus id, falling back to first host_pci candidate";
        return candidates.front();
    }

    std::vector<std::string> gpu_ancestry = buildPciAncestry(gpu_pci);
    if (gpu_ancestry.empty()) {
        NIXL_DEBUG << "[DocaDmaProxy] Unable to build GPU PCI ancestry for "
                  << gpu_pci << ", falling back to first host_pci candidate";
        return candidates.front();
    }

    int best_distance = std::numeric_limits<int>::max();
    HostEndpointCandidate best_candidate = candidates.front();
    bool found_affinity_match = false;
    for (const auto& candidate : candidates) {
        std::vector<std::string> candidate_ancestry =
            buildPciAncestry(candidate.pci_addr);
        if (candidate_ancestry.empty()) {
            NIXL_DEBUG << "[DocaDmaProxy] host_pci candidate " << candidate.pci_addr
                      << " has no sysfs ancestry, skipping affinity scoring";
            continue;
        }

        int distance = computePciTreeDistance(gpu_ancestry, candidate_ancestry);
        size_t lca_depth = findCommonPrefixDepth(gpu_ancestry, candidate_ancestry);
        NIXL_DEBUG << "[DocaDmaProxy] host_pci candidate " << candidate.pci_addr
                  << " tree_distance=" << distance
                  << " lca_depth=" << lca_depth
                  << " gpu_pci=" << gpu_pci;

        if (distance == std::numeric_limits<int>::max()) {
            continue;
        }

        if (!found_affinity_match || distance < best_distance) {
            found_affinity_match = true;
            best_distance = distance;
            best_candidate = candidate;
        }
    }

    if (!found_affinity_match) {
        NIXL_DEBUG << "[DocaDmaProxy] No host_pci candidate had a usable PCIe tree "
                  << "distance for gpu_pci=" << gpu_pci
                  << ", falling back to first candidate "
                  << candidates.front().pci_addr;
        return candidates.front();
    }

    return best_candidate;
}

// ---------------------------------------------------------------------------
// Request handle: background worker
// ---------------------------------------------------------------------------
void
nixlDocaDmaProxyReqH::executeTransfer(struct ctrl_channel *ch, struct doca_dev * /*dev*/) {
    state.store(IN_PROGRESS);
    NIXL_DEBUG << "[DocaDmaProxy] [xfer] Worker thread started, op="
              << (operation == NIXL_WRITE ? "WRITE" : "READ")
              << " segments=" << segments.size();

    if (segments.empty()) {
        errorCode = -1;
        state.store(ERROR);
        return;
    }

    // Determine max batch size from control channel message size limit
    uint32_t max_msg_size = ctrl_channel_get_max_msg_size(ch);
    size_t header_size = offsetof(dma_batch_request_t, segments);
    size_t max_batch_from_msg = DMA_BATCH_MAX_SEGMENTS;
    if (max_msg_size > 0 && max_msg_size > header_size) {
        max_batch_from_msg = (max_msg_size - header_size) / sizeof(dma_batch_segment_t);
        if (max_batch_from_msg == 0) max_batch_from_msg = 1;
    }
    const size_t max_batch = std::min(static_cast<size_t>(DMA_BATCH_MAX_SEGMENTS), max_batch_from_msg);

    NIXL_DEBUG << "[DocaDmaProxy] [xfer] Control channel max_msg_size=" << max_msg_size
              << " header_size=" << header_size << " seg_size=" << sizeof(dma_batch_segment_t)
              << " effective_max_batch=" << max_batch;

    size_t seg_idx = 0;
    bool overall_success = true;

    while (seg_idx < segments.size() && overall_success) {
        // Group consecutive segments that share the same exportDesc.
        // Each exportDesc corresponds to a distinct DOCA mmap, so a single
        // batch request can only use one exportDesc.
        const auto& first_seg = segments[seg_idx];
        const auto& current_desc = first_seg.exportDesc;

        size_t batch_end = seg_idx;
        while (batch_end < segments.size() &&
               segments[batch_end].exportDesc == current_desc &&
               (batch_end - seg_idx) < max_batch) {
            batch_end++;
        }
        size_t batch_size = batch_end - seg_idx;

        dma_batch_request_t batch_req;
        std::memset(&batch_req, 0, sizeof(batch_req));
        batch_req.magic = DMA_TRANSFER_MAGIC;
        batch_req.version = DMA_TRANSFER_VERSION;
        batch_req.type = (operation == NIXL_WRITE) ? DMA_REQ_BATCH_PUSH : DMA_REQ_BATCH_PULL;
        batch_req.num_segments = static_cast<uint32_t>(batch_size);
        batch_req.request_id = 1;
        std::snprintf(batch_req.host_pci_addr, sizeof(batch_req.host_pci_addr), "%s", hostPci.c_str());

        batch_req.export_desc_len = static_cast<uint32_t>(current_desc.size());
        std::memcpy(batch_req.export_desc, current_desc.data(), current_desc.size());

        for (size_t i = 0; i < batch_size; ++i) {
            const auto& seg = segments[seg_idx + i];
            batch_req.segments[i].remote_addr = seg.remoteAddr;
            batch_req.segments[i].transfer_size_bytes = seg.xferLen;
            std::snprintf(batch_req.segments[i].dpu_path, DMA_PATH_LEN, "%s", seg.dpuPath.c_str());
        }

        size_t send_size = offsetof(dma_batch_request_t, segments) + batch_size * sizeof(dma_batch_segment_t);

        NIXL_DEBUG << "[DocaDmaProxy] [xfer] Sending batch request segments=["
                  << seg_idx << "-" << (seg_idx + batch_size - 1)
                  << "] payload_size=" << send_size;

        doca_error_t send_ret = ctrl_channel_send(ch, &batch_req, static_cast<uint32_t>(send_size));
        if (send_ret != DOCA_SUCCESS) {
            NIXL_ERROR << "[DocaDmaProxy] [xfer] ctrl_channel_send failed: "
                      << doca_error_get_descr(send_ret);
            overall_success = false;
            break;
        }

        dma_transfer_response_t resp;
        std::memset(&resp, 0, sizeof(resp));
        uint32_t msg_len = 0;
        doca_error_t recv_ret = ctrl_channel_wait_for_message(ch, &resp, sizeof(resp), &msg_len);
        if (recv_ret != DOCA_SUCCESS) {
            NIXL_ERROR << "[DocaDmaProxy] [xfer] ctrl_channel_wait_for_message failed: "
                      << doca_error_get_descr(recv_ret);
            overall_success = false;
            break;
        }
        if (msg_len != sizeof(resp)) {
            NIXL_ERROR << "[DocaDmaProxy] [xfer] Response size mismatch: got "
                      << msg_len << " expected " << sizeof(resp);
            overall_success = false;
            break;
        }
        if (resp.magic != DMA_TRANSFER_MAGIC || resp.version != DMA_TRANSFER_VERSION) {
            NIXL_ERROR << "[DocaDmaProxy] [xfer] Response magic/version mismatch";
            overall_success = false;
            break;
        }
        if (resp.status != 0) {
            NIXL_ERROR << "[DocaDmaProxy] [xfer] Batch response error: status=" << resp.status
                      << " error_code=" << resp.error_code;
            overall_success = false;
            break;
        }

        NIXL_DEBUG << "[DocaDmaProxy] [xfer] Batch completed, transferred=" << resp.transfer_size_bytes
                  << " bytes, dma=" << resp.dma_seconds << "s, io=" << resp.io_seconds << "s";

        seg_idx += batch_size;
    }

    if (overall_success) {
        NIXL_DEBUG << "[DocaDmaProxy] [xfer] Transfer completed successfully";
        state.store(COMPLETED);
    } else {
        errorCode = -1;
        state.store(ERROR);
    }
}

// ---------------------------------------------------------------------------
// Engine
// ---------------------------------------------------------------------------
nixlDocaDmaProxyEngine::nixlDocaDmaProxyEngine(const nixlBackendInitParams *init_params)
    : nixlBackendEngine(init_params),
      ch_(nullptr),
      dev_(nullptr) {

    std::string gpu_id_str;
    if (getInitParam("gpu_id", gpu_id_str) == NIXL_SUCCESS) {
        gpuId_ = std::stoi(gpu_id_str);
    } else {
        gpuId_ = 0;
    }

    if (getInitParam("service_name", serviceName_) != NIXL_SUCCESS || serviceName_.empty()) {
        serviceName_ = DEFAULT_SERVICE_NAME;
    }

    uint16_t port = DEFAULT_TCP_PORT;
    std::string port_str;
    if (getInitParam("port", port_str) == NIXL_SUCCESS) {
        port = static_cast<uint16_t>(std::stoul(port_str));
    }
    std::string dpu_host;
    (void)getInitParam("dpu_host", dpu_host);
    (void)getInitParam("host_pci", hostPci_);
    {
        std::vector<HostEndpointCandidate> host_pci_candidates =
            splitHostEndpointCandidates(hostPci_);
        if (!host_pci_candidates.empty()) {
            for (auto& candidate : host_pci_candidates) {
                if (candidate.dpu_host.empty()) {
                    candidate.dpu_host = dpu_host;
                }
                if (!candidate.port.has_value()) {
                    candidate.port = port;
                }
            }

            HostEndpointCandidate selected_endpoint =
                selectBestHostEndpoint(host_pci_candidates, gpuId_);
            std::string endpoint_info = "[DocaDmaProxy] host_pci candidates=" + hostPci_
                + " selected=" + selected_endpoint.pci_addr
                + " for gpu_id=" + std::to_string(gpuId_);
            if (!selected_endpoint.dpu_host.empty()) {
                endpoint_info += " dpu_host=" + selected_endpoint.dpu_host;
                if (selected_endpoint.port.has_value()) {
                    endpoint_info += ":" + std::to_string(*selected_endpoint.port);
                }
            }
            NIXL_DEBUG << endpoint_info;

            hostPci_ = selected_endpoint.pci_addr;
            dpu_host = selected_endpoint.dpu_host;
            if (selected_endpoint.port.has_value()) {
                port = *selected_endpoint.port;
            }
        }
    }

    std::string ctrl_mode;
    (void)getInitParam("ctrl_mode", ctrl_mode);

    try {
        CUDA_CHECK(cudaSetDevice(gpuId_));
        cudaDeviceProp prop;
        CUDA_CHECK(cudaGetDeviceProperties(&prop, gpuId_));
        NIXL_INFO << "[DocaDmaProxy] Plugin version: " << DOCA_DMA_PROXY_PLUGIN_VERSION;
        NIXL_INFO << "[DocaDmaProxy] Backend build timestamp: " << __DATE__ << " " << __TIME__;
        NIXL_INFO << "[DocaDmaProxy] Using GPU " << gpuId_ << ": " << prop.name;
    } catch (const std::exception& e) {
        NIXL_ERROR << "[DocaDmaProxy] CUDA init failed: " << e.what();
        initErr = true;
        return;
    }

    if (!hostPci_.empty()) {
        doca_error_t result = open_dma_device_by_pci(hostPci_.c_str(), &dev_);
        if (result != DOCA_SUCCESS) {
            NIXL_ERROR << "[DocaDmaProxy] Failed to open DOCA device " << hostPci_
                      << ": " << doca_error_get_descr(result);
            initErr = true;
            return;
        }
    } else {
        NIXL_WARN << "[DocaDmaProxy] Warning: 'host_pci' not provided. VRAM_SEG registration will fail.";
    }

    doca_error_t result = DOCA_ERROR_UNKNOWN;

    if (ctrl_mode == "tcp") {
        if (dpu_host.empty()) {
            NIXL_ERROR << "[DocaDmaProxy] Error: ctrl_mode=tcp requires 'dpu_host'";
            initErr = true;
            return;
        }
        result = ctrl_channel_tcp_client_create(dpu_host.c_str(), port, &ch_);
        if (result != DOCA_SUCCESS) {
            NIXL_ERROR << "[DocaDmaProxy] Failed to create TCP client: "
                      << doca_error_get_descr(result);
            initErr = true;
            return;
        }
        NIXL_INFO << "[DocaDmaProxy] TCP client connected to " << dpu_host << ":" << port;

    } else if (ctrl_mode == "comch") {
        if (hostPci_.empty()) {
            NIXL_ERROR << "[DocaDmaProxy] Error: ctrl_mode=comch requires 'host_pci'";
            initErr = true;
            return;
        }
        result = ctrl_channel_comch_client_create(serviceName_.c_str(), hostPci_.c_str(), &ch_);
        if (result != DOCA_SUCCESS) {
            NIXL_ERROR << "[DocaDmaProxy] Failed to create COMCH client: "
                      << doca_error_get_descr(result);
            initErr = true;
            return;
        }
        NIXL_INFO << "[DocaDmaProxy] COMCH client connected to service '"
                  << serviceName_ << "'";

    } else {
        if (!hostPci_.empty()) {
            result = ctrl_channel_comch_client_create(serviceName_.c_str(), hostPci_.c_str(), &ch_);
            if (result == DOCA_SUCCESS) {
                NIXL_INFO << "[DocaDmaProxy] COMCH client connected to service '"
                          << serviceName_ << "'";
            } else {
                NIXL_ERROR << "[DocaDmaProxy] COMCH client failed: "
                          << doca_error_get_descr(result);
            }
        }

        if (ch_ == nullptr && !dpu_host.empty()) {
            NIXL_ERROR << "[DocaDmaProxy] Falling back to TCP ...";
            result = ctrl_channel_tcp_client_create(dpu_host.c_str(), port, &ch_);
            if (result == DOCA_SUCCESS) {
                NIXL_INFO << "[DocaDmaProxy] TCP client connected to " << dpu_host << ":" << port;
            } else {
                NIXL_ERROR << "[DocaDmaProxy] TCP fallback also failed: "
                          << doca_error_get_descr(result);
            }
        }

        if (ch_ == nullptr) {
            NIXL_ERROR << "[DocaDmaProxy] Error: neither COMCH nor TCP could be established. "
                      << "Provide 'host_pci' for COMCH or 'dpu_host' (and optionally 'port') for TCP.";
            initErr = true;
            return;
        }
    }

    result = ctrl_channel_wait_for_connection(ch_);
    if (result != DOCA_SUCCESS) {
        NIXL_ERROR << "[DocaDmaProxy] wait_for_connection failed: "
                  << doca_error_get_descr(result);
        initErr = true;
        return;
    }
    NIXL_INFO << "[DocaDmaProxy] Control channel ready";
}

nixlDocaDmaProxyEngine::~nixlDocaDmaProxyEngine() {
    if (ch_) ctrl_channel_destroy(ch_);
    if (dev_) doca_dev_close(dev_);
}

nixl_status_t
nixlDocaDmaProxyEngine::registerMem(const nixlBlobDesc &mem,
                                    const nixl_mem_t &nixl_mem,
                                    nixlBackendMD *&out) {
    std::lock_guard<std::mutex> lock(mutex_);

    NIXL_DEBUG << "[DocaDmaProxy] [" << DOCA_DMA_PROXY_PLUGIN_VERSION << "] registerMem called for mem type="
              << static_cast<int>(nixl_mem)
              << " addr=" << mem.addr << " len=" << mem.len
              << " metaInfo=" << mem.metaInfo
              << " dev=" << dev_;

    if (nixl_mem == VRAM_SEG) {
        if (mem.len == 0) {
            NIXL_ERROR << "[DocaDmaProxy] registerMem failed: len == 0";
            return NIXL_ERR_INVALID_PARAM;
        }
        if (!dev_) {
            NIXL_ERROR << "[DocaDmaProxy] Cannot register VRAM without DOCA device. "
                      << "Provide 'host_pci' in backend params.";
            return NIXL_ERR_BACKEND;
        }
        void* gpuPtr = reinterpret_cast<void*>(mem.addr);
        int gpuId = static_cast<int>(mem.devId);

        struct doca_mmap* mmap = nullptr;
        const void* desc = nullptr;
        size_t desc_len = 0;
        uint32_t permissions = DOCA_ACCESS_FLAG_PCI_READ_WRITE;

        doca_error_t result = doca_mmap_create(&mmap);
        NIXL_DEBUG << "[DocaDmaProxy] doca_mmap_create => " << doca_error_get_descr(result);
        if (result == DOCA_SUCCESS) {
            result = doca_mmap_add_dev(mmap, dev_);
            NIXL_DEBUG << "[DocaDmaProxy] doca_mmap_add_dev => " << doca_error_get_descr(result);
        }
        if (result == DOCA_SUCCESS) {
            result = doca_mmap_set_memrange(mmap, gpuPtr, mem.len);
            NIXL_DEBUG << "[DocaDmaProxy] doca_mmap_set_memrange(ptr=" << gpuPtr << ", len=" << mem.len << ") => " << doca_error_get_descr(result);
        }
        if (result == DOCA_SUCCESS) {
            result = doca_mmap_set_permissions(mmap, permissions);
            NIXL_DEBUG << "[DocaDmaProxy] doca_mmap_set_permissions(READ_WRITE) => " << doca_error_get_descr(result);
        }
        if (result == DOCA_SUCCESS) {
            result = doca_mmap_start(mmap);
            NIXL_DEBUG << "[DocaDmaProxy] doca_mmap_start(READ_WRITE) => " << doca_error_get_descr(result);
        }
        if (result != DOCA_SUCCESS && mmap) {
            NIXL_DEBUG << "[DocaDmaProxy] READ_WRITE failed, trying READ_ONLY fallback...";
            doca_mmap_destroy(mmap);
            mmap = nullptr;
            result = doca_mmap_create(&mmap);
            if (result == DOCA_SUCCESS) result = doca_mmap_add_dev(mmap, dev_);
            if (result == DOCA_SUCCESS) result = doca_mmap_set_memrange(mmap, gpuPtr, mem.len);
            if (result == DOCA_SUCCESS) {
                permissions = DOCA_ACCESS_FLAG_PCI_READ_ONLY;
                result = doca_mmap_set_permissions(mmap, permissions);
                NIXL_DEBUG << "[DocaDmaProxy] doca_mmap_set_permissions(READ_ONLY) => " << doca_error_get_descr(result);
            }
            if (result == DOCA_SUCCESS) {
                result = doca_mmap_start(mmap);
                NIXL_DEBUG << "[DocaDmaProxy] doca_mmap_start(READ_ONLY) => " << doca_error_get_descr(result);
            }
        }
        if (result == DOCA_SUCCESS) {
            result = doca_mmap_export_pci(mmap, dev_, &desc, &desc_len);
            NIXL_DEBUG << "[DocaDmaProxy] doca_mmap_export_pci => " << doca_error_get_descr(result) << ", desc_len=" << desc_len;
        }

        if (result != DOCA_SUCCESS) {
            NIXL_ERROR << "[DocaDmaProxy] registerMem DOCA pipeline failed, final error: " << doca_error_get_descr(result);
            if (mmap) doca_mmap_destroy(mmap);
            return NIXL_ERR_BACKEND;
        }
        if (desc_len > DMA_EXPORT_DESC_MAX) {
            NIXL_ERROR << "[DocaDmaProxy] desc_len " << desc_len << " exceeds max " << DMA_EXPORT_DESC_MAX;
            doca_mmap_destroy(mmap);
            return NIXL_ERR_BACKEND;
        }

        NIXL_INFO << "[DocaDmaProxy] [" << DOCA_DMA_PROXY_PLUGIN_VERSION << "] registerMem VRAM success, gpuId=" << gpuId << " desc_len=" << desc_len;
        out = new nixlDocaDmaProxyMD(mmap, desc, desc_len, gpuPtr, mem.len, gpuId);
        return NIXL_SUCCESS;
    }

    if (nixl_mem == OBJ_SEG) {
        std::string key;
        if (!mem.metaInfo.empty()) {
            key = mem.metaInfo;
        }
        size_t size = mem.len;
        NIXL_DEBUG << "[Doca-REG] FILE/OBJ nixl_mem=" << nixl_mem
                  << " key=[" << key << "]"
                  << " len=" << size
                  << " devId=" << mem.devId
                  << " addr=" << mem.addr
                  << " this=" << this
                  << " knownKeys_size=" << knownKeys_.size();
        if (nixl_mem == OBJ_SEG && !key.empty()) {
            knownKeys_.insert(key);
        }
        out = new nixlDocaDmaProxyFileMD(key, size);
        return NIXL_SUCCESS;
    }

    return NIXL_ERR_NOT_SUPPORTED;
}

nixl_status_t
nixlDocaDmaProxyEngine::deregisterMem(nixlBackendMD *meta) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!meta) return NIXL_ERR_INVALID_PARAM;

    nixlDocaDmaProxyMD *md = dynamic_cast<nixlDocaDmaProxyMD *>(meta);
    if (md && md->mmap) {
        NIXL_DEBUG << "[Doca-DEREG] VRAM md=" << meta;
        doca_mmap_destroy(md->mmap);
    } else {
        nixlDocaDmaProxyFileMD *file_md = dynamic_cast<nixlDocaDmaProxyFileMD *>(meta);
        if (file_md) {
            NIXL_DEBUG << "[Doca-DEREG] FILE/OBJ md=" << meta
                      << " path=[" << file_md->path << "]"
                      << " knownKeys_size=" << knownKeys_.size();
        } else {
            NIXL_DEBUG << "[Doca-DEREG] UNKNOWN md=" << meta;
        }
    }
    delete meta;
    return NIXL_SUCCESS;
}

nixl_status_t
nixlDocaDmaProxyEngine::connect(const std::string & /*remote_agent*/) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ch_) return NIXL_ERR_BACKEND;
    return NIXL_SUCCESS;
}

nixl_status_t
nixlDocaDmaProxyEngine::disconnect(const std::string & /*remote_agent*/) {
    return NIXL_SUCCESS;
}

nixl_status_t
nixlDocaDmaProxyEngine::getPublicData(const nixlBackendMD *meta, std::string &str) const {
    const nixlDocaDmaProxyMD *md = dynamic_cast<const nixlDocaDmaProxyMD *>(meta);
    if (md) {
        str.assign(reinterpret_cast<const char*>(md->exportDesc.data()),
                   md->exportDesc.size());
        return NIXL_SUCCESS;
    }
    const nixlDocaDmaProxyFileMD *file_md = dynamic_cast<const nixlDocaDmaProxyFileMD *>(meta);
    if (file_md) {
        str.clear();
        return NIXL_SUCCESS;
    }
    return NIXL_ERR_INVALID_PARAM;
}

nixl_status_t
nixlDocaDmaProxyEngine::getConnInfo(std::string &str) const {
    str = serviceName_;
    return NIXL_SUCCESS;
}

nixl_status_t
nixlDocaDmaProxyEngine::loadRemoteConnInfo(const std::string & /*remote_agent*/,
                                           const std::string & /*remote_conn_info*/) {
    return NIXL_SUCCESS;
}

nixl_status_t
nixlDocaDmaProxyEngine::prepXfer(const nixl_xfer_op_t &operation,
                                 const nixl_meta_dlist_t &local,
                                 const nixl_meta_dlist_t &remote,
                                 const std::string & /*remote_agent*/,
                                 nixlBackendReqH *&handle,
                                 const nixl_opt_b_args_t * /*opt_args*/) const {
    std::lock_guard<std::mutex> lock(mutex_);

    NIXL_DEBUG << "[DocaDmaProxy] prepXfer op=" << operation
              << " local.count=" << local.descCount()
              << " remote.count=" << remote.descCount();

    if (operation != NIXL_READ && operation != NIXL_WRITE) {
        NIXL_ERROR << "[DocaDmaProxy] prepXfer failed: invalid operation";
        return NIXL_ERR_INVALID_PARAM;
    }
    if (local.descCount() == 0 || remote.descCount() == 0) {
        NIXL_ERROR << "[DocaDmaProxy] prepXfer failed: empty descriptor list";
        return NIXL_ERR_INVALID_PARAM;
    }
    if (local.descCount() != remote.descCount()) {
        NIXL_ERROR << "[DocaDmaProxy] prepXfer failed: local and remote descriptor counts mismatch";
        return NIXL_ERR_INVALID_PARAM;
    }

    nixl_mem_t local_type = local.getType();
    nixl_mem_t remote_type = remote.getType();

    if (local_type != VRAM_SEG || remote_type != OBJ_SEG) {
        NIXL_ERROR << "[DocaDmaProxy] Transfer requires VRAM_SEG <-> OBJ_SEG";
        return NIXL_ERR_INVALID_PARAM;
    }

    auto req = new nixlDocaDmaProxyReqH(operation, hostPci_);

    auto local_it = local.begin();
    auto remote_it = remote.begin();
    size_t seg_idx = 0;
    for (; local_it != local.end() && remote_it != remote.end();
         ++local_it, ++remote_it, ++seg_idx) {
        nixlDocaDmaProxyMD *md = static_cast<nixlDocaDmaProxyMD *>(local_it->metadataP);
        if (!md) {
            NIXL_ERROR << "[DocaDmaProxy] Invalid local VRAM metadata at segment " << seg_idx;
            delete req;
            return NIXL_ERR_INVALID_PARAM;
        }

        uint64_t remoteAddr = local_it->addr;
        NIXL_DEBUG << "[DocaDmaProxy] [prepXfer] segment[" << seg_idx << "] local_addr=0x"
                  << std::hex << local_it->addr << std::dec
                  << " local_len=" << local_it->len
                  << " remoteAddr=0x" << std::hex << remoteAddr << std::dec
                  << " remote_len=" << remote_it->len;
        NIXL_DEBUG << "[Doca-PREP] seg[" << seg_idx << "] remote.metadataP=" << remote_it->metadataP
                  << " remote.addr=" << remote_it->addr
                  << " remote.len=" << remote_it->len
                  << " remote.devId=" << remote_it->devId;
        nixlDocaDmaProxyFileMD *file_md =
            static_cast<nixlDocaDmaProxyFileMD *>(remote_it->metadataP);
        if (!file_md) {
            NIXL_ERROR << "[DocaDmaProxy] Invalid remote FILE/OBJ metadata";
            delete req;
            return NIXL_ERR_INVALID_PARAM;
        }

        NIXL_DEBUG << "[Doca-PREP] seg[" << seg_idx << "] file_md->path=[" << file_md->path << "]"
                  << " file_md->size=" << file_md->size;

        std::string dpuPath = file_md->path;
        if (dpuPath.empty()) {
            NIXL_ERROR << "[DocaDmaProxy] DPU file path is empty";
            delete req;
            return NIXL_ERR_INVALID_PARAM;
        }

        size_t xferLen = 0;
        if (operation == NIXL_WRITE) {
            xferLen = (local_it->len > 0) ? local_it->len : remote_it->len;
        } else {
            xferLen = (remote_it->len > 0) ? remote_it->len : local_it->len;
        }

        if (operation == NIXL_WRITE) {
            if (xferLen == 0) {
                NIXL_ERROR << "[DocaDmaProxy] WRITE requires non-zero transfer length";
                delete req;
                return NIXL_ERR_INVALID_PARAM;
            }
            uint64_t end_addr = remoteAddr + xferLen;
            uint64_t gpu_end = reinterpret_cast<uint64_t>(md->gpuPtr) + md->len;
            if (end_addr > gpu_end) {
                NIXL_ERROR << "[DocaDmaProxy] WRITE exceeds GPU buffer bounds: "
                          << "end_addr=" << end_addr
                          << " gpu_end=" << gpu_end
                          << " gpuPtr=" << md->gpuPtr
                          << " gpuLen=" << md->len
                          << " seg=" << seg_idx;
                delete req;
                return NIXL_ERR_INVALID_PARAM;
            }
        }

        req->addSegment(remoteAddr, xferLen, dpuPath, md->exportDesc);
    }

    NIXL_DEBUG << "[DocaDmaProxy] Prepared batch transfer with " << req->segments.size() << " segments";
    handle = req;
    return NIXL_SUCCESS;
}

nixl_status_t
nixlDocaDmaProxyEngine::postXfer(const nixl_xfer_op_t & /*operation*/,
                                 const nixl_meta_dlist_t & /*local*/,
                                 const nixl_meta_dlist_t & /*remote*/,
                                 const std::string & /*remote_agent*/,
                                 nixlBackendReqH *&handle,
                                 const nixl_opt_b_args_t * /*opt_args*/) const {
    std::lock_guard<std::mutex> lock(mutex_);

    NIXL_DEBUG << "[DocaDmaProxy] postXfer handle=" << handle;

    if (!handle) return NIXL_ERR_INVALID_PARAM;

    nixlDocaDmaProxyReqH *req = static_cast<nixlDocaDmaProxyReqH *>(handle);
    if (req->state != nixlDocaDmaProxyReqH::PREPARED) {
        return NIXL_ERR_REPOST_ACTIVE;
    }

    if (!ch_) return NIXL_ERR_BACKEND;

    req->worker = std::thread(&nixlDocaDmaProxyReqH::executeTransfer, req, ch_, dev_);

    return NIXL_IN_PROG;
}

nixl_status_t
nixlDocaDmaProxyEngine::checkXfer(nixlBackendReqH *handle) const {
    if (!handle) return NIXL_ERR_INVALID_PARAM;

    nixlDocaDmaProxyReqH *req = static_cast<nixlDocaDmaProxyReqH *>(handle);
    nixlDocaDmaProxyReqH::State s = req->state.load();

    if (s == nixlDocaDmaProxyReqH::COMPLETED) {
        if (req->worker.joinable()) req->worker.join();
        return NIXL_SUCCESS;
    } else if (s == nixlDocaDmaProxyReqH::ERROR) {
        if (req->worker.joinable()) req->worker.join();
        return NIXL_ERR_BACKEND;
    } else if (s == nixlDocaDmaProxyReqH::IN_PROGRESS) {
        return NIXL_IN_PROG;
    }

    return NIXL_IN_PROG;
}

nixl_status_t
nixlDocaDmaProxyEngine::queryMem(const nixl_reg_dlist_t &descs,
                                 std::vector<nixl_query_resp_t> &resp) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = descs.begin(); it != descs.end(); ++it) {
        bool exists = knownKeys_.count(it->metaInfo) > 0;
        resp.emplace_back(exists ? nixl_query_resp_t{nixl_b_params_t{}} : std::nullopt);
    }
    return NIXL_SUCCESS;
}

nixl_status_t
nixlDocaDmaProxyEngine::releaseReqH(nixlBackendReqH *handle) const {
    if (!handle) return NIXL_SUCCESS;

    nixlDocaDmaProxyReqH *req = static_cast<nixlDocaDmaProxyReqH *>(handle);
    if (req->worker.joinable()) req->worker.join();
    delete req;
    return NIXL_SUCCESS;
}
