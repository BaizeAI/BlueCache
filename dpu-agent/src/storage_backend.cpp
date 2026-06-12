#include <doca_error.h>
#include <nixl.h>
#include <nixl_descriptors.h>
#include <nixl_params.h>
#include <nixl_types.h>

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <chrono>
#include <cctype>
#include <string>
#include <thread>
#include <vector>

#include "app_log.h"
#include "storage_backend.h"

#define NIXL_LOCAL_AGENT_NAME "DPU_DMA_PROXY_STORAGE"
#define XDFS_DEFAULT_TIMEOUT_MS "30000"
#define XDFS_DEFAULT_POLICY_ID "1"

static doca_error_t nixl_to_doca_error(nixl_status_t status)
{
	if (status == NIXL_SUCCESS)
		return DOCA_SUCCESS;
	if (status == NIXL_ERR_INVALID_PARAM)
		return DOCA_ERROR_INVALID_VALUE;
	return DOCA_ERROR_IO_FAILED;
}

static double elapsed_seconds(const struct timespec *start, const struct timespec *end)
{
	return (double)(end->tv_sec - start->tv_sec) +
	       (double)(end->tv_nsec - start->tv_nsec) / 1e9;
}

static doca_error_t wait_nixl_request(nixlAgent *agent, nixlXferReqH *req)
{
	nixl_status_t status = NIXL_IN_PROG;

	while (status == NIXL_IN_PROG) {
		status = agent->getXferStatus(req);
		if (status == NIXL_IN_PROG) {
			// Busy-wait for a short time before sleeping
			for (int i = 0; i < 100 && status == NIXL_IN_PROG; i++) {
				status = agent->getXferStatus(req);
			}
			if (status == NIXL_IN_PROG)
				std::this_thread::sleep_for(std::chrono::microseconds(100));
		}
	}
	return nixl_to_doca_error(status);
}

static std::string sanitize_key_component(const std::string &value)
{
	std::string out = value;

	for (char &ch : out) {
		if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '-' && ch != '_')
			ch = '_';
	}
	return out;
}

class posix_storage_backend : public storage_backend {
public:
	const char *plugin_name() const override { return "POSIX"; }
	nixl_mem_t remote_segment() const override { return FILE_SEG; }
	const char *remote_segment_name() const override { return "FILE_SEG"; }
	void apply_plugin_params(nixl_b_params_t *params) const override { (void)params; }

	doca_error_t register_transfer_segments(dma_runtime *runtime,
						nixl_reg_dlist_t *dram_reg,
						nixl_reg_dlist_t *remote_reg,
						int fd,
						const char *file_path,
						uint64_t total_size) override
	{
		nixl_status_t status;

		dram_reg->addDesc(nixlBlobDesc(reinterpret_cast<uintptr_t>(runtime->stage_buffer),
					       runtime->stage_size,
					       0,
					       "dpu_stage_buffer"));
		status = runtime->nixl_agent->registerMem(*dram_reg, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL registerMem(DRAM_SEG) failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
			return DOCA_ERROR_IO_FAILED;
		}

		remote_reg->addDesc(nixlBlobDesc(0, total_size, (uint64_t)fd, std::string(file_path)));
		status = runtime->nixl_agent->registerMem(*remote_reg, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL registerMem(FILE_SEG) failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
			(void)runtime->nixl_agent->deregisterMem(*dram_reg, &runtime->nixl_opt_args);
			return DOCA_ERROR_IO_FAILED;
		}

		return DOCA_SUCCESS;
	}

	void deregister_transfer_segments(dma_runtime *runtime,
					  nixl_reg_dlist_t *dram_reg,
					  nixl_reg_dlist_t *remote_reg) override
	{
		nixl_status_t status;

		status = runtime->nixl_agent->deregisterMem(*remote_reg, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL deregisterMem(FILE_SEG) failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
		}

		status = runtime->nixl_agent->deregisterMem(*dram_reg, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL deregisterMem(DRAM_SEG) failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
		}
	}

	doca_error_t transfer_chunk(dma_runtime *runtime,
				    int fd,
				    uint64_t file_offset,
				    void *local_addr,
				    size_t size,
				    bool write_to_file,
				    double *io_seconds) override
	{
		struct timespec io_start = {}, io_end = {};
		nixl_xfer_dlist_t local_xfer(DRAM_SEG);
		nixl_xfer_dlist_t remote_xfer(FILE_SEG);
		nixlXferReqH *req = NULL;
		nixl_status_t status;
		doca_error_t result;

		local_xfer.addDesc(nixlBasicDesc(reinterpret_cast<uintptr_t>(local_addr), size, 0));
		remote_xfer.addDesc(nixlBasicDesc(file_offset, size, (uint64_t)fd));

		status = runtime->nixl_agent->createXferReq(write_to_file ? NIXL_WRITE : NIXL_READ,
							     local_xfer,
							     remote_xfer,
							     NIXL_LOCAL_AGENT_NAME,
							     req,
							     &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL createXferReq failed: status=%s(%d)",
				      nixlEnumStrings::statusStr(status).c_str(), (int)status);
			return DOCA_ERROR_IO_FAILED;
		}
		APP_LOG_DEBUG("[POSIX] createXferReq success");

		clock_gettime(CLOCK_MONOTONIC, &io_start);
		status = runtime->nixl_agent->postXferReq(req);
		APP_LOG_DEBUG("[POSIX] postXferReq status=%s(%d)",
			     nixlEnumStrings::statusStr(status).c_str(), (int)status);
		if (status != NIXL_SUCCESS && status != NIXL_IN_PROG) {
			APP_LOG_ERROR("NIXL postXferReq failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
			(void)runtime->nixl_agent->releaseXferReq(req);
			return DOCA_ERROR_IO_FAILED;
		}

		result = status == NIXL_SUCCESS ? DOCA_SUCCESS : wait_nixl_request(runtime->nixl_agent, req);
		clock_gettime(CLOCK_MONOTONIC, &io_end);
		*io_seconds += elapsed_seconds(&io_start, &io_end);
		APP_LOG_INFO("[POSIX] transfer complete: result=%d io_time=%.6f", (int)result, *io_seconds);

		status = runtime->nixl_agent->releaseXferReq(req);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL releaseXferReq failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
			if (result == DOCA_SUCCESS)
				result = DOCA_ERROR_IO_FAILED;
		}

		return result;
	}
};

class xdfs_storage_backend : public storage_backend {
public:
	explicit xdfs_storage_backend(const char *plugin_name) : plugin_name_(plugin_name) {}

	const char *plugin_name() const override { return plugin_name_; }
	nixl_mem_t remote_segment() const override { return OBJ_SEG; }
	const char *remote_segment_name() const override { return "OBJ_SEG"; }

	void apply_plugin_params(nixl_b_params_t *params) const override
	{
		const char *timeout_ms = getenv("NIXL_XDFS_TIMEOUT_MS");
		const char *policy_id = getenv("NIXL_XDFS_POLICY_ID");
		const char *conf = getenv("NIXL_XDFS_CONF");

		(*params)["timeout_ms"] = timeout_ms != NULL ? timeout_ms : XDFS_DEFAULT_TIMEOUT_MS;
		(*params)["policy_id"] = policy_id != NULL ? policy_id : XDFS_DEFAULT_POLICY_ID;

		if (conf != NULL && conf[0] != '\0')
			(*params)["conf"] = conf;
	}

	doca_error_t register_transfer_segments(dma_runtime *runtime,
						nixl_reg_dlist_t *dram_reg,
						nixl_reg_dlist_t *remote_reg,
						int _,
						const char *file_path,
						uint64_t total_size) override
	{
		nixl_status_t status;
		const std::string path_part = sanitize_key_component(file_path);
		const uint64_t pid = (uint64_t)getpid();

		APP_LOG_INFO("[XDFS] register_transfer_segments: file_path=%s total_size=%" PRIu64 " pid=%" PRIu64,
			     file_path, total_size, pid);

		dram_reg->addDesc(nixlBlobDesc(reinterpret_cast<uintptr_t>(runtime->stage_buffer),
					       runtime->stage_size,
					       0,
					       "dpu_stage_buffer"));
		status = runtime->nixl_agent->registerMem(*dram_reg, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL registerMem(DRAM_SEG) failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
			return DOCA_ERROR_IO_FAILED;
		}
		APP_LOG_INFO("[XDFS] registerMem(DRAM_SEG) success: stage_buffer=%p stage_size=%" PRIu64,
			     runtime->stage_buffer, runtime->stage_size);

		snprintf(key_prefix_,
			 sizeof(key_prefix_),
			 "%s_pid_%" PRIu64,
			 path_part.c_str(),
			 pid);

		APP_LOG_DEBUG("[XDFS] generated key_prefix=%s", key_prefix_);

		remote_reg->addDesc(nixlBlobDesc(0, total_size, 0, key_prefix_));
		status = runtime->nixl_agent->registerMem(*remote_reg, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL registerMem(OBJ_SEG) failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
			(void)runtime->nixl_agent->deregisterMem(*dram_reg, &runtime->nixl_opt_args);
			return DOCA_ERROR_IO_FAILED;
		}
		APP_LOG_INFO("[XDFS] registerMem(OBJ_SEG) success: key_prefix=%s total_size=%" PRIu64,
			     key_prefix_, total_size);

		return DOCA_SUCCESS;
	}

	void deregister_transfer_segments(dma_runtime *runtime,
					  nixl_reg_dlist_t *dram_reg,
					  nixl_reg_dlist_t *remote_reg) override
	{
		nixl_status_t status;

		status = runtime->nixl_agent->deregisterMem(*remote_reg, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL deregisterMem(OBJ_SEG) failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
		}

		status = runtime->nixl_agent->deregisterMem(*dram_reg, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL deregisterMem(DRAM_SEG) failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
		}

		key_prefix_[0] = '\0';
	}

	doca_error_t transfer_chunk(dma_runtime *runtime,
				    int _,
				    uint64_t file_offset,
				    void *local_addr,
				    size_t size,
				    bool write_to_file,
				    double *io_seconds) override
	{
		struct timespec t1, t2, t3, t4, t5;
		nixl_xfer_dlist_t local_xfer(DRAM_SEG);
		nixl_xfer_dlist_t remote_xfer(OBJ_SEG);
		nixlXferReqH *req = NULL;
		nixl_status_t status;
		doca_error_t result;

		(void)file_offset;
		(void)_;
		clock_gettime(CLOCK_MONOTONIC, &t1);

		local_xfer.addDesc(nixlBasicDesc(reinterpret_cast<uintptr_t>(local_addr), size, 0));
		remote_xfer.addDesc(nixlBlobDesc(0, size, 0, key_prefix_));

		result = validate_before_read(runtime, key_prefix_, write_to_file);
		clock_gettime(CLOCK_MONOTONIC, &t2);
		if (result != DOCA_SUCCESS)
			return result;

		status = runtime->nixl_agent->createXferReq(write_to_file ? NIXL_WRITE : NIXL_READ,
							     local_xfer,
							     remote_xfer,
							     NIXL_LOCAL_AGENT_NAME,
							     req,
							     &runtime->nixl_opt_args);
		clock_gettime(CLOCK_MONOTONIC, &t3);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL createXferReq failed: status=%s(%d)",
				      nixlEnumStrings::statusStr(status).c_str(), (int)status);
			return DOCA_ERROR_IO_FAILED;
		}

		status = runtime->nixl_agent->postXferReq(req);
		clock_gettime(CLOCK_MONOTONIC, &t4);
		if (status != NIXL_SUCCESS && status != NIXL_IN_PROG) {
			APP_LOG_ERROR("NIXL postXferReq failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
			(void)runtime->nixl_agent->releaseXferReq(req);
			return DOCA_ERROR_IO_FAILED;
		}

		result = status == NIXL_SUCCESS ? DOCA_SUCCESS : wait_nixl_request(runtime->nixl_agent, req);
		clock_gettime(CLOCK_MONOTONIC, &t5);
		*io_seconds += elapsed_seconds(&t1, &t5);

		double validate_ms = elapsed_seconds(&t1, &t2) * 1e3;
		double create_ms   = elapsed_seconds(&t2, &t3) * 1e3;
		double post_ms     = elapsed_seconds(&t3, &t4) * 1e3;
		double wait_ms     = elapsed_seconds(&t4, &t5) * 1e3;
		APP_LOG_DEBUG("[XDFS] CHUNK-TIME validate=%.3fms create=%.3fms post=%.3fms wait=%.3fms total=%.3fms addr=%p",
		       validate_ms, create_ms, post_ms, wait_ms,
		       validate_ms + create_ms + post_ms + wait_ms, local_addr);

		status = runtime->nixl_agent->releaseXferReq(req);
		if (status != NIXL_SUCCESS) {
			APP_LOG_ERROR("NIXL releaseXferReq failed: %s",
				      nixlEnumStrings::statusStr(status).c_str());
			if (result == DOCA_SUCCESS)
				result = DOCA_ERROR_IO_FAILED;
		}

		return result;
	}

protected:
	virtual doca_error_t validate_before_read(dma_runtime *runtime,
						  const std::string &key,
						  bool write_to_file)
	{
		(void)runtime;
		(void)key;
		(void)write_to_file;
		return DOCA_SUCCESS;
	}

private:
	const char *plugin_name_;
	char key_prefix_[256] = {};
};

class xdfs_kv_storage_backend : public xdfs_storage_backend {
public:
	xdfs_kv_storage_backend() : xdfs_storage_backend("XDFS_KV") {}

	void apply_plugin_params(nixl_b_params_t *params) const override
	{
		xdfs_storage_backend::apply_plugin_params(params);
		const char *redis_endpoint = getenv("NIXL_XDFS_KV_REDIS");
		if (redis_endpoint != NULL && redis_endpoint[0] != '\0')
			(*params)["redis_endpoint"] = redis_endpoint;
	}

protected:
	doca_error_t validate_before_read(dma_runtime *runtime,
					  const std::string &key,
					  bool write_to_file) override
	{
		bool exists = false;
		doca_error_t result;

		if (write_to_file || getenv("NIXL_XDFS_KV_VERIFY_QUERY") == NULL)
			return DOCA_SUCCESS;

		result = query_key(runtime, key, &exists);
		if (result != DOCA_SUCCESS)
			return result;
		if (!exists) {
			APP_LOG_ERROR("XDFS_KV queryMem key check failed: key=%s", key.c_str());
			return DOCA_ERROR_NOT_FOUND;
		}
		return DOCA_SUCCESS;
	}

private:
	doca_error_t query_key(dma_runtime *runtime, const std::string &key, bool *exists)
	{
		nixl_reg_dlist_t query_list(OBJ_SEG);
		std::vector<nixl_query_resp_t> response;
		nixl_status_t status;

		query_list.addDesc(nixlBlobDesc(0, 0, 0, key));
		status = runtime->nixl_agent->queryMem(query_list, response, &runtime->nixl_opt_args);
		if (status != NIXL_SUCCESS)
			return nixl_to_doca_error(status);
		if (response.empty())
			return DOCA_ERROR_NOT_FOUND;

		*exists = response[0].has_value();
		return DOCA_SUCCESS;
	}
};

static storage_backend *create_backend_instance(storage_backend_type backend_type)
{
	switch (backend_type) {
	case STORAGE_BACKEND_POSIX:
		return new posix_storage_backend();
	case STORAGE_BACKEND_XDFS:
		return new xdfs_storage_backend("XDFS");
	case STORAGE_BACKEND_XDFS_KV:
		return new xdfs_kv_storage_backend();
	default:
		return NULL;
	}
}

doca_error_t parse_storage_backend(const char *name, storage_backend_type *backend_type)
{
	std::string backend_name = name == NULL ? "" : name;

	if (backend_name == "posix") {
		*backend_type = STORAGE_BACKEND_POSIX;
		return DOCA_SUCCESS;
	}
	if (backend_name == "xdfs") {
		*backend_type = STORAGE_BACKEND_XDFS;
		return DOCA_SUCCESS;
	}
	if (backend_name == "xdfs_kv") {
		*backend_type = STORAGE_BACKEND_XDFS_KV;
		return DOCA_SUCCESS;
	}
	return DOCA_ERROR_INVALID_VALUE;
}

const char *storage_backend_name(storage_backend_type backend_type)
{
	switch (backend_type) {
	case STORAGE_BACKEND_POSIX:
		return "posix";
	case STORAGE_BACKEND_XDFS:
		return "xdfs";
	case STORAGE_BACKEND_XDFS_KV:
		return "xdfs_kv";
	default:
		return "unknown";
	}
}

nixl_mem_t storage_backend_remote_segment(const dma_runtime *runtime)
{
	if (runtime->storage_backend_impl == NULL)
		return FILE_SEG;
	return runtime->storage_backend_impl->remote_segment();
}

doca_error_t create_storage_backend_runtime(dma_runtime *runtime)
{
	nixl_mem_list_t mems;
	nixl_b_params_t params;
	nixl_status_t status;
	nixlAgentConfig cfg;

	runtime->storage_backend_impl = create_backend_instance(runtime->backend_type);
	if (runtime->storage_backend_impl == NULL)
		return DOCA_ERROR_INVALID_VALUE;

	cfg.useProgThread = false;
	runtime->nixl_agent = new nixlAgent(NIXL_LOCAL_AGENT_NAME, cfg);

	status = runtime->nixl_agent->getPluginParams(runtime->storage_backend_impl->plugin_name(), mems, params);
	if (status != NIXL_SUCCESS) {
		APP_LOG_ERROR("NIXL getPluginParams(%s) failed: %s",
			      runtime->storage_backend_impl->plugin_name(),
			      nixlEnumStrings::statusStr(status).c_str());
		return DOCA_ERROR_INITIALIZATION;
	}

	runtime->storage_backend_impl->apply_plugin_params(&params);
	status = runtime->nixl_agent->createBackend(
		runtime->storage_backend_impl->plugin_name(), params, runtime->nixl_storage_backend);
	if (status != NIXL_SUCCESS) {
		APP_LOG_ERROR("NIXL createBackend(%s) failed: %s",
			      runtime->storage_backend_impl->plugin_name(),
			      nixlEnumStrings::statusStr(status).c_str());
		return DOCA_ERROR_INITIALIZATION;
	}

	runtime->nixl_opt_args.backends.push_back(runtime->nixl_storage_backend);
	runtime->nixl_initialized = true;
	return DOCA_SUCCESS;
}

doca_error_t register_storage_transfer_segments(dma_runtime *runtime,
						nixl_reg_dlist_t *dram_reg,
						nixl_reg_dlist_t *remote_reg,
						int fd,
						const char *file_path,
						uint64_t total_size)
{
	if (runtime->storage_backend_impl == NULL)
		return DOCA_ERROR_DRIVER;
	return runtime->storage_backend_impl->register_transfer_segments(
		runtime, dram_reg, remote_reg, fd, file_path, total_size);
}

void deregister_storage_transfer_segments(dma_runtime *runtime,
					  nixl_reg_dlist_t *dram_reg,
					  nixl_reg_dlist_t *remote_reg)
{
	if (runtime->storage_backend_impl == NULL)
		return;
	runtime->storage_backend_impl->deregister_transfer_segments(runtime, dram_reg, remote_reg);
}

doca_error_t transfer_storage_chunk_with_nixl(dma_runtime *runtime,
					      int fd,
					      uint64_t file_offset,
					      void *local_addr,
					      size_t size,
					      bool write_to_file,
					      double *io_seconds)
{
	if (runtime->storage_backend_impl == NULL)
		return DOCA_ERROR_DRIVER;
	return runtime->storage_backend_impl->transfer_chunk(
		runtime, fd, file_offset, local_addr, size, write_to_file, io_seconds);
}
