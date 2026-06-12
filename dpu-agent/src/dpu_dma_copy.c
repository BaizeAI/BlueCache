/*
 * dpu_dma_copy.c - Minimal DPU-side DMA copy service (Memory-backed version)
 *
 * Control plane: DOCA Comch
 * Data plane: DOCA DMA with remote mmap import
 *
 * Supported flows:
 *   1. Host GPU -> DPU memory
 *   2. DPU memory -> Host GPU
 */

#include <doca_buf.h>
#include <doca_buf_inventory.h>
#include <doca_comch.h>
#include <doca_ctx.h>
#include <doca_dev.h>
#include <doca_dma.h>
#include <doca_error.h>
#include <doca_mmap.h>
#include <doca_pe.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <stddef.h>
#include <sched.h>
#include <vector>

#include "app_log.h"
#include "ctrl_channel.h"
#include "dma_transfer.h"
#include "doca_device_utils.h"
#include "dpu_runtime.hpp"
#include "storage_backend.h"

#define DEFAULT_STAGE_MIB 256ULL
#define DEFAULT_QUEUE_DEPTH 4U
#define DEFAULT_SERVICE_NAME "gpu_dpu_dma_copy"

struct transfer_stats {
	double dma_seconds;
	double io_seconds;
	double total_seconds;
	double dma_bandwidth_gbps;   /* end-to-end bandwidth (total_size / total_seconds) */
	double storage_bw_gbps;      /* storage-only bandwidth (total_size / io_seconds) */
	double dma_only_bw_gbps;     /* DMA-only bandwidth (total_size / dma_seconds) */
};

static void destroy_runtime(struct dma_runtime *runtime);
static doca_error_t init_worker_runtime(struct doca_dev *shared_dev,
					struct dma_runtime *runtime,
					uint64_t stage_size_bytes,
					uint64_t requested_chunk_size,
					uint32_t queue_depth,
					bool use_odirect);

static double elapsed_seconds(const struct timespec *start, const struct timespec *end)
{
	return (double)(end->tv_sec - start->tv_sec) +
	       (double)(end->tv_nsec - start->tv_nsec) / 1e9;
}

static void dma_task_completed_cb(struct doca_dma_task_memcpy *task,
				  union doca_data task_user_data,
				  union doca_data ctx_user_data)
{
	struct dma_runtime *runtime = (struct dma_runtime *)ctx_user_data.ptr;
	doca_error_t *slot_result = (doca_error_t *)task_user_data.ptr;

	(void)task;
	*slot_result = DOCA_SUCCESS;
	--runtime->num_remaining_tasks;
}

static void dma_task_error_cb(struct doca_dma_task_memcpy *task,
			      union doca_data task_user_data,
			      union doca_data ctx_user_data)
{
	struct dma_runtime *runtime = (struct dma_runtime *)ctx_user_data.ptr;
	doca_error_t *slot_result = (doca_error_t *)task_user_data.ptr;

	*slot_result = doca_task_get_status(doca_dma_task_memcpy_as_task(task));
	--runtime->num_remaining_tasks;
}

static doca_error_t create_runtime(struct dma_runtime *runtime,
				   const char *pci_addr,
				   uint64_t stage_size_bytes,
				   uint64_t requested_chunk_size,
				   uint64_t storage_chunk_size,
				   int num_workers,
				   uint32_t queue_depth,
				   storage_backend_type backend_type,
				   bool use_odirect)
{
	doca_error_t result;

	*runtime = {};
	runtime->backend_type = backend_type;
	runtime->use_odirect = use_odirect;

	result = open_dma_device_by_pci(pci_addr, &runtime->dev);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = init_worker_runtime(runtime->dev, runtime, stage_size_bytes,
				     requested_chunk_size, queue_depth, use_odirect);
	if (result != DOCA_SUCCESS)
		goto fail;

	/* Must set these AFTER init_worker_runtime because it zeroes *runtime */
	runtime->storage_chunk_size = storage_chunk_size;
	runtime->num_workers = num_workers;

	result = create_storage_backend_runtime(runtime);
	if (result != DOCA_SUCCESS)
		goto fail;

	runtime->owns_dev = true;
	return DOCA_SUCCESS;

fail:
	if (runtime->dev != NULL)
		(void)doca_dev_close(runtime->dev);
	*runtime = {};
	return result;
}

static void fini_worker_runtime(struct dma_runtime *runtime)
{
	if (runtime->slot_pool != NULL) {
		free(runtime->slot_pool);
		runtime->slot_pool = NULL;
	}
	if (runtime->nixl_mutex != NULL) {
		delete runtime->nixl_mutex;
		runtime->nixl_mutex = NULL;
	}

	if (runtime->nixl_agent != NULL) {
		delete runtime->nixl_agent;
		runtime->nixl_agent = NULL;
	}
	runtime->nixl_storage_backend = NULL;
	runtime->nixl_opt_args.backends.clear();
	runtime->nixl_initialized = false;
	if (runtime->storage_backend_impl != NULL) {
		delete runtime->storage_backend_impl;
		runtime->storage_backend_impl = NULL;
	}
	if (runtime->local_mmap != NULL)
		(void)doca_mmap_destroy(runtime->local_mmap);
	if (runtime->buf_inv != NULL) {
		(void)doca_buf_inventory_stop(runtime->buf_inv);
		(void)doca_buf_inventory_destroy(runtime->buf_inv);
	}
	if (runtime->ctx != NULL) {
		(void)doca_ctx_stop(runtime->ctx);
	}
	if (runtime->dma != NULL)
		(void)doca_dma_destroy(runtime->dma);
	if (runtime->pe != NULL)
		(void)doca_pe_destroy(runtime->pe);
	free(runtime->stage_buffer);
}

static void destroy_runtime(struct dma_runtime *runtime)
{
	fini_worker_runtime(runtime);
	if (runtime->owns_dev && runtime->dev != NULL)
		(void)doca_dev_close(runtime->dev);
	*runtime = {};
}

static doca_error_t init_worker_runtime(struct doca_dev *shared_dev,
					struct dma_runtime *runtime,
					uint64_t stage_size_bytes,
					uint64_t requested_chunk_size,
					uint32_t queue_depth,
					bool use_odirect)
{
	union doca_data ctx_data = {0};
	uint64_t stage_chunk_limit;
	doca_error_t result;
	storage_backend_type saved_backend_type = runtime->backend_type;

	*runtime = {};
	runtime->backend_type = saved_backend_type;
	runtime->use_odirect = use_odirect;

	runtime->dev = shared_dev;
	runtime->owns_dev = false;

	runtime->queue_depth = queue_depth;
	runtime->stage_size = stage_size_bytes;
	if (posix_memalign(&runtime->stage_buffer, 4096, runtime->stage_size) != 0) {
		result = DOCA_ERROR_NO_MEMORY;
		goto fail;
	}
	memset(runtime->stage_buffer, 0, runtime->stage_size);

	result = doca_pe_create(&runtime->pe);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_dma_create(runtime->dev, &runtime->dma);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_dma_cap_task_memcpy_get_max_buf_size(doca_dev_as_devinfo(runtime->dev), &runtime->max_dma_size);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_dma_task_memcpy_set_conf(runtime->dma,
					       dma_task_completed_cb,
					       dma_task_error_cb,
					       runtime->queue_depth);
	if (result != DOCA_SUCCESS)
		goto fail;

	runtime->ctx = doca_dma_as_ctx(runtime->dma);
	result = doca_pe_connect_ctx(runtime->pe, runtime->ctx);
	if (result != DOCA_SUCCESS)
		goto fail;

	ctx_data.ptr = runtime;
	result = doca_ctx_set_user_data(runtime->ctx, ctx_data);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_ctx_start(runtime->ctx);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_buf_inventory_create(runtime->queue_depth * 2, &runtime->buf_inv);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_buf_inventory_start(runtime->buf_inv);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_mmap_create(&runtime->local_mmap);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_mmap_add_dev(runtime->local_mmap, runtime->dev);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_mmap_set_memrange(runtime->local_mmap, runtime->stage_buffer, runtime->stage_size);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_mmap_set_permissions(runtime->local_mmap, DOCA_ACCESS_FLAG_LOCAL_READ_WRITE);
	if (result != DOCA_SUCCESS)
		goto fail;

	result = doca_mmap_start(runtime->local_mmap);
	if (result != DOCA_SUCCESS)
		goto fail;

	stage_chunk_limit = runtime->stage_size / runtime->queue_depth;
	if (stage_chunk_limit == 0)
		goto fail_invalid;

	runtime->chunk_size = requested_chunk_size == 0 ? runtime->max_dma_size : requested_chunk_size;
	if (runtime->chunk_size > runtime->max_dma_size)
		runtime->chunk_size = runtime->max_dma_size;
	if (runtime->chunk_size > stage_chunk_limit)
		runtime->chunk_size = stage_chunk_limit;
	if (runtime->chunk_size == 0)
		goto fail_invalid;

	if (use_odirect) {
		runtime->chunk_size &= ~(4096ULL - 1);
		if (runtime->chunk_size == 0) {
			APP_LOG_ERROR("chunk_size too small or misaligned for O_DIRECT");
			goto fail_invalid;
		}
		APP_LOG_INFO("[DPU] O_DIRECT enabled, chunk_size aligned to %" PRIu64 " bytes", runtime->chunk_size);
	}

	// ====== Initialize pipeline slot pool ======
	runtime->slot_pool = (pipeline_slot_t*)calloc(runtime->queue_depth, sizeof(pipeline_slot_t));
	if (runtime->slot_pool == NULL) {
		result = DOCA_ERROR_NO_MEMORY;
		goto fail;
	}
	for (uint32_t i = 0; i < runtime->queue_depth; i++) {
		runtime->slot_pool[i].state = SLOT_IDLE;
		runtime->slot_pool[i].local_addr = (uint8_t*)runtime->stage_buffer + i * runtime->chunk_size;
		runtime->slot_pool[i].fd = -1;
		runtime->slot_pool[i].base.src_buf = NULL;
		runtime->slot_pool[i].base.dst_buf = NULL;
		runtime->slot_pool[i].base.task = NULL;
		runtime->slot_pool[i].base.task_result = DOCA_ERROR_UNKNOWN;
	}
	runtime->nixl_mutex = new std::mutex();

	return DOCA_SUCCESS;

fail_invalid:
	result = DOCA_ERROR_INVALID_VALUE;
fail:
	fini_worker_runtime(runtime);
	return result;
}

static void release_slot(struct dma_slot *slot)
{
	if (slot->task != NULL) {
		doca_task_free(doca_dma_task_memcpy_as_task(slot->task));
		slot->task = NULL;
	}
	if (slot->src_buf != NULL) {
		(void)doca_buf_dec_refcount(slot->src_buf, NULL);
		slot->src_buf = NULL;
	}
	if (slot->dst_buf != NULL) {
		(void)doca_buf_dec_refcount(slot->dst_buf, NULL);
		slot->dst_buf = NULL;
	}
}

static doca_error_t submit_one_dma_task(struct dma_runtime *runtime,
					struct doca_mmap *remote_mmap,
					uint64_t remote_addr,
					void *local_addr,
					size_t size,
					bool pull_from_remote,
					pipeline_slot_t *slot)
{
	struct doca_buf *src_buf;
	struct doca_buf *dst_buf;
	union doca_data task_data = {0};
	doca_error_t result;

	result = doca_buf_inventory_buf_get_by_addr(runtime->buf_inv,
						    runtime->local_mmap,
						    local_addr,
						    size,
						    &slot->base.src_buf);
	if (result != DOCA_SUCCESS)
		return result;

	result = doca_buf_inventory_buf_get_by_addr(runtime->buf_inv,
						    remote_mmap,
						    (void *)(uintptr_t)remote_addr,
						    size,
						    &slot->base.dst_buf);
	if (result != DOCA_SUCCESS)
		return result;

	if (pull_from_remote) {
		src_buf = slot->base.dst_buf;
		dst_buf = slot->base.src_buf;
		result = doca_buf_set_data(src_buf, (void *)(uintptr_t)remote_addr, size);
	} else {
		src_buf = slot->base.src_buf;
		dst_buf = slot->base.dst_buf;
		result = doca_buf_set_data(src_buf, local_addr, size);
	}
	if (result != DOCA_SUCCESS)
		return result;

	task_data.ptr = &slot->base.task_result;
	result = doca_dma_task_memcpy_alloc_init(runtime->dma, src_buf, dst_buf, task_data, &slot->base.task);
	if (result != DOCA_SUCCESS)
		return result;

	result = doca_task_submit(doca_dma_task_memcpy_as_task(slot->base.task));
	if (result != DOCA_SUCCESS)
		return result;

	return DOCA_SUCCESS;
}

static doca_error_t submit_dma_batch_with_storage(struct dma_runtime *runtime,
						  struct doca_mmap *remote_mmap,
						  uint64_t remote_addr_base,
						  uint64_t file_offset,
						  uint64_t bytes_left,
						  bool pull_from_remote,
						  int fd,
						  size_t *processed_bytes,
						  double *dma_seconds,
						  double *io_seconds)
{
	struct dma_slot *slots = NULL;
	struct timespec dma_start = {}, dma_end = {};
	size_t slot_count = 0;
	doca_error_t result = DOCA_SUCCESS;

	slots = (struct dma_slot *)calloc(runtime->queue_depth, sizeof(*slots));
	if (slots == NULL)
		return DOCA_ERROR_NO_MEMORY;

	while (slot_count < runtime->queue_depth && bytes_left > 0) {
		struct dma_slot *slot = &slots[slot_count];
		size_t curr_size = (size_t)(bytes_left > runtime->chunk_size ? runtime->chunk_size : bytes_left);
		uint64_t curr_offset = file_offset + *processed_bytes;
		uint64_t remote_addr = remote_addr_base + curr_offset;
		union doca_data task_data = {0};
		struct doca_buf *src_buf;
		struct doca_buf *dst_buf;

		slot->local_addr = (uint8_t *)runtime->stage_buffer + slot_count * runtime->chunk_size;
		slot->size = curr_size;
		slot->task_result = DOCA_ERROR_UNKNOWN;
		slot->file_offset = curr_offset;

		if (!pull_from_remote) {
			result = transfer_storage_chunk_with_nixl(runtime,
								  fd,
								  slot->file_offset,
								  slot->local_addr,
								  curr_size,
								  false,
								  io_seconds);
			if (result != DOCA_SUCCESS)
				goto cleanup;
		}

		result = doca_buf_inventory_buf_get_by_addr(runtime->buf_inv,
							    runtime->local_mmap,
							    slot->local_addr,
							    curr_size,
							    &slot->src_buf);
		if (result != DOCA_SUCCESS)
			goto cleanup;

		result = doca_buf_inventory_buf_get_by_addr(runtime->buf_inv,
							    remote_mmap,
							    (void *)(uintptr_t)remote_addr,
							    curr_size,
							    &slot->dst_buf);
		if (result != DOCA_SUCCESS)
			goto cleanup;

		if (pull_from_remote) {
			src_buf = slot->dst_buf;
			dst_buf = slot->src_buf;
			result = doca_buf_set_data(src_buf, (void *)(uintptr_t)remote_addr, curr_size);
		} else {
			src_buf = slot->src_buf;
			dst_buf = slot->dst_buf;
			result = doca_buf_set_data(src_buf, slot->local_addr, curr_size);
		}
		if (result != DOCA_SUCCESS)
			goto cleanup;

		task_data.ptr = &slot->task_result;
		result = doca_dma_task_memcpy_alloc_init(runtime->dma, src_buf, dst_buf, task_data, &slot->task);
		if (result != DOCA_SUCCESS)
			goto cleanup;

		result = doca_task_submit(doca_dma_task_memcpy_as_task(slot->task));
		if (result != DOCA_SUCCESS)
			goto cleanup;

		runtime->num_remaining_tasks++;
		slot_count++;
		bytes_left -= curr_size;
		*processed_bytes += curr_size;
	}

	clock_gettime(CLOCK_MONOTONIC, &dma_start);
	while (runtime->num_remaining_tasks > 0) {
		if (doca_pe_progress(runtime->pe) == 0)
			sched_yield();
	}
	clock_gettime(CLOCK_MONOTONIC, &dma_end);
	*dma_seconds += elapsed_seconds(&dma_start, &dma_end);

	for (size_t i = 0; i < slot_count; ++i) {
		if (slots[i].task_result != DOCA_SUCCESS) {
			result = slots[i].task_result;
			goto cleanup;
		}
	}

	if (pull_from_remote) {
		for (size_t i = 0; i < slot_count; ++i) {
			result = transfer_storage_chunk_with_nixl(runtime,
								  fd,
								  slots[i].file_offset,
								  slots[i].local_addr,
								  slots[i].size,
								  true,
								  io_seconds);
			if (result != DOCA_SUCCESS)
				goto cleanup;
		}
	}

cleanup:
	while (runtime->num_remaining_tasks > 0) {
		if (doca_pe_progress(runtime->pe) == 0)
			sched_yield();
	}
	for (size_t i = 0; i < runtime->queue_depth; ++i)
		release_slot(&slots[i]);
	free(slots);
	return result;
}

static doca_error_t stream_remote_and_storage(struct dma_runtime *runtime,
					      struct doca_mmap *remote_mmap,
					      uint64_t remote_addr,
					      uint64_t total_size,
					      bool pull_from_remote,
					      int fd,
					      const char *file_path,
					      struct transfer_stats *stats)
{
	struct timespec total_start = {}, total_end = {};
	size_t processed = 0;
	doca_error_t result = DOCA_SUCCESS;
	nixl_reg_dlist_t dram_reg(DRAM_SEG);
	nixl_reg_dlist_t remote_reg(storage_backend_remote_segment(runtime));
	bool registered = false;

	memset(stats, 0, sizeof(*stats));
	result = register_storage_transfer_segments(runtime,
							    &dram_reg,
							    &remote_reg,
							    fd,
							    file_path,
							    total_size);
	if (result != DOCA_SUCCESS)
		return result;
	registered = true;

	clock_gettime(CLOCK_MONOTONIC, &total_start);

	while (processed < total_size) {
		result = submit_dma_batch_with_storage(runtime,
						       remote_mmap,
						       remote_addr,
						       0,
						       total_size - processed,
						       pull_from_remote,
						       fd,
						       &processed,
						       &stats->dma_seconds,
						       &stats->io_seconds);
		if (result != DOCA_SUCCESS)
			break;
	}

	clock_gettime(CLOCK_MONOTONIC, &total_end);
	stats->total_seconds = elapsed_seconds(&total_start, &total_end);
	if (stats->dma_seconds > 0.0)
		stats->dma_only_bw_gbps = ((double)total_size / stats->dma_seconds) / 1e9;
	else
		stats->dma_only_bw_gbps = 0.0;
	if (stats->io_seconds > 0.0)
		stats->storage_bw_gbps = ((double)total_size / stats->io_seconds) / 1e9;
	else
		stats->storage_bw_gbps = 0.0;
	if (stats->total_seconds > 0.0)
		stats->dma_bandwidth_gbps = ((double)total_size / stats->total_seconds) / 1e9;
	else
		stats->dma_bandwidth_gbps = 0.0;

	if (registered)
		deregister_storage_transfer_segments(runtime, &dram_reg, &remote_reg);
	return result;
}

// ====== Pull pipeline: async storage read + DMA overlap ======

typedef struct {
	struct dma_runtime *runtime;
	struct doca_mmap *remote_mmap;
	uint64_t remote_addr_base;
	uint64_t file_offset_base;
	uint64_t total_bytes;
	int fd;
	pipeline_slot_t *slots;
	uint32_t num_slots;
	BlockingQueue<pipeline_slot_t*> free_slots;
	BlockingQueue<pipeline_slot_t*> ready_for_dma;
	std::atomic<size_t> total_chunks;
	std::atomic<size_t> read_submitted;
	std::atomic<size_t> read_done;
	std::atomic<size_t> dma_done;
	std::atomic<bool> stop_workers;
	std::mutex *nixl_mutex;
	std::atomic<long long> total_io_us;
	struct timespec t_first_read_start;
	struct timespec t_last_read_done;
} pull_pipeline_t;

static void pull_storage_worker(int worker_id, pull_pipeline_t *pipeline)
{
	int slots_per_storage = (int)(pipeline->runtime->storage_chunk_size /
				      pipeline->runtime->chunk_size);
	size_t chunk_size = pipeline->runtime->chunk_size;
	std::vector<pipeline_slot_t *> slots;

	while (!pipeline->stop_workers.load()) {
		/* 1. Atomically claim a batch of chunk IDs */
		size_t base_chunk_id = pipeline->read_submitted.fetch_add(
			slots_per_storage);
		if (base_chunk_id >= pipeline->total_chunks.load())
			break;

		size_t remaining = pipeline->total_chunks.load() - base_chunk_id;
		size_t count = (remaining < (size_t)slots_per_storage)
			       ? remaining
			       : (size_t)slots_per_storage;

		/* 2. Acquire enough DMA slots from the free pool */
		slots.clear();
		for (size_t i = 0; i < count; i++) {
			pipeline_slot_t *slot = nullptr;
			if (!pipeline->free_slots.pop(slot, 50)) {
				if (pipeline->stop_workers.load())
					goto worker_exit;
				i--;
				continue;
			}
			if (slot == nullptr)
				goto worker_exit;
			slots.push_back(slot);
		}

		/* 3. Compute aggregate storage I/O parameters */
		uint64_t storage_offset = base_chunk_id * chunk_size;
		size_t storage_size = 0;
		for (size_t i = 0; i < count; i++) {
			uint64_t off = (base_chunk_id + i) * chunk_size;
			size_t actual = (off + chunk_size > pipeline->total_bytes)
					? (pipeline->total_bytes - off)
					: chunk_size;
			storage_size += actual;
		}
		void *nixl_local_addr = (uint8_t *)pipeline->runtime->stage_buffer +
					storage_offset;

		/* 4. Issue one NIXL read for the whole batch */
		struct timespec t0, t1;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		if (base_chunk_id == 0)
			clock_gettime(CLOCK_MONOTONIC,
				      &pipeline->t_first_read_start);

		double io_sec = 0;
		doca_error_t result = transfer_storage_chunk_with_nixl(
			pipeline->runtime,
			pipeline->fd,
			pipeline->file_offset_base + storage_offset,
			nixl_local_addr,
			storage_size,
			false,
			&io_sec);

		clock_gettime(CLOCK_MONOTONIC, &t1);
		clock_gettime(CLOCK_MONOTONIC, &pipeline->t_last_read_done);
		pipeline->total_io_us.fetch_add((long long)(io_sec * 1e6));

		APP_LOG_TRACE("[WORKER-%d] STORAGE chunk[%zu..%zu] size=%zu result=%d "
		       "io=%.3fms",
		       worker_id, base_chunk_id,
		       base_chunk_id + count - 1, storage_size,
		       (int)result, io_sec * 1e3);

		if (result != DOCA_SUCCESS) {
			APP_LOG_ERROR("[PullStorageWorker-%d] Read chunks [%zu..%zu] "
				"failed: %s",
				worker_id, base_chunk_id,
				base_chunk_id + count - 1,
				doca_error_get_descr(result));
		}

		/* 5. Push individual DMA chunks to the DMA thread */
		for (size_t i = 0; i < count; i++) {
			pipeline_slot_t *slot = slots[i];
			size_t chunk_id = base_chunk_id + i;
			uint64_t offset = chunk_id * chunk_size;
			size_t actual_size = (offset + chunk_size >
					      pipeline->total_bytes)
					     ? (pipeline->total_bytes - offset)
					     : chunk_size;

			slot->state = SLOT_READ_IN_PROGRESS;
			slot->chunk_id = (uint32_t)chunk_id;
			slot->file_offset = pipeline->file_offset_base + offset;
			slot->size = actual_size;
			slot->fd = pipeline->fd;
			slot->local_addr =
				(uint8_t *)pipeline->runtime->stage_buffer + offset;
			slot->base.task_result = DOCA_ERROR_UNKNOWN;

			slot->t_read_start = t0;
			slot->t_read_done = t1;

			slot->state = SLOT_READY_FOR_DMA;
			pipeline->ready_for_dma.push(slot);
			pipeline->read_done.fetch_add(1);
		}
	}

worker_exit:
	for (auto *s : slots) {
		if (s != nullptr)
			pipeline->free_slots.push(s);
	}
}

static doca_error_t stream_pull_pipeline(struct dma_runtime *runtime,
					  struct doca_mmap *remote_mmap,
					  uint64_t remote_addr,
					  uint64_t total_size,
					  int fd,
					  const char *file_path,
					  struct transfer_stats *stats)
{
	struct timespec total_start, total_end;
	doca_error_t result = DOCA_SUCCESS;
	size_t chunk_size = runtime->chunk_size;
	uint64_t storage_chunk_size = runtime->storage_chunk_size;
	int num_workers = runtime->num_workers;
	int slots_per_storage = (int)(storage_chunk_size / chunk_size);
	APP_LOG_INFO("[DPU] stream_pull_pipeline: total_size=%" PRIu64 " storage_chunk=%zu dma_chunk=%zu qd=%u workers=%d slots_per_io=%d",
	       total_size, storage_chunk_size, chunk_size, runtime->queue_depth, num_workers, slots_per_storage);
	size_t total_chunks = (total_size + chunk_size - 1) / chunk_size;

	pull_pipeline_t pipeline;
	pipeline.runtime = runtime;
	pipeline.remote_mmap = remote_mmap;
	pipeline.remote_addr_base = remote_addr;
	pipeline.file_offset_base = 0;
	pipeline.total_bytes = total_size;
	pipeline.fd = fd;
	pipeline.total_chunks = total_chunks;
	pipeline.read_submitted = 0;
	pipeline.read_done = 0;
	pipeline.dma_done = 0;
	pipeline.stop_workers = false;
	pipeline.nixl_mutex = runtime->nixl_mutex;
	pipeline.total_io_us = 0;
	pipeline.t_first_read_start = {0, 0};
	pipeline.t_last_read_done = {0, 0};

	// Stats tracking
	double dma_seconds = 0.0;
	struct timespec dma_batch_start = {}, dma_batch_end = {};

	pipeline.slots = runtime->slot_pool;
	pipeline.num_slots = runtime->queue_depth;
	for (uint32_t i = 0; i < runtime->queue_depth; i++) {
		pipeline.slots[i].state = SLOT_IDLE;
		pipeline.slots[i].base.task_result = DOCA_ERROR_UNKNOWN;
		pipeline.slots[i].base.src_buf = NULL;
		pipeline.slots[i].base.dst_buf = NULL;
		pipeline.slots[i].base.task = NULL;
		pipeline.free_slots.push(&pipeline.slots[i]);
	}

	nixl_reg_dlist_t dram_reg(DRAM_SEG);
	nixl_reg_dlist_t remote_reg(storage_backend_remote_segment(runtime));
	result = register_storage_transfer_segments(runtime, &dram_reg, &remote_reg,
						     fd, file_path, total_size);
	if (result != DOCA_SUCCESS)
		goto cleanup;

	{
		clock_gettime(CLOCK_MONOTONIC, &total_start);

		std::vector<std::thread> workers;
		for (int i = 0; i < num_workers; i++) {
			workers.emplace_back(pull_storage_worker, i, &pipeline);
		}

		size_t dma_submitted = 0;
		bool dma_timer_started = false;

		while (pipeline.dma_done.load() < total_chunks) {
			(void)doca_pe_progress(runtime->pe);

			for (uint32_t i = 0; i < runtime->queue_depth; i++) {
				pipeline_slot_t *slot = &pipeline.slots[i];

				if (slot->state == SLOT_DMA_SUBMITTED &&
				    slot->base.task_result != DOCA_ERROR_UNKNOWN) {

					if (slot->base.task_result != DOCA_SUCCESS) {
						result = slot->base.task_result;
						goto pipeline_cleanup;
					}

					clock_gettime(CLOCK_MONOTONIC, &slot->t_dma_done);
					pipeline.dma_done.fetch_add(1);
					slot->state = SLOT_DMA_DONE;

					double storage_ms = elapsed_seconds(&slot->t_read_start, &slot->t_read_done) * 1e3;
					double queue_ms   = elapsed_seconds(&slot->t_read_done, &slot->t_dma_submit) * 1e3;
					double dma_ms     = elapsed_seconds(&slot->t_dma_submit, &slot->t_dma_done) * 1e3;
					double total_ms   = elapsed_seconds(&slot->t_read_start, &slot->t_dma_done) * 1e3;
					APP_LOG_TRACE("[CHUNK-%u] timeline: storage=%.2fms queue_wait=%.2fms dma=%.2fms total=%.2fms",
					       slot->chunk_id, storage_ms, queue_ms, dma_ms, total_ms);

					release_slot(&slot->base);
					slot->base.task_result = DOCA_ERROR_UNKNOWN;
					slot->state = SLOT_IDLE;
					pipeline.free_slots.push(slot);
				}
			}

			size_t active_dma = 0;
			for (uint32_t i = 0; i < runtime->queue_depth; i++) {
				if (pipeline.slots[i].state == SLOT_DMA_SUBMITTED)
					active_dma++;
			}

			if (active_dma > 0 && !dma_timer_started) {
				clock_gettime(CLOCK_MONOTONIC, &dma_batch_start);
				dma_timer_started = true;
			}

			while (active_dma < runtime->queue_depth && dma_submitted < total_chunks) {
				pipeline_slot_t *slot = nullptr;
				if (!pipeline.ready_for_dma.try_pop(slot))
					break;

				uint64_t chunk_remote_addr = remote_addr + slot->chunk_id * chunk_size;

				result = submit_one_dma_task(runtime, remote_mmap, chunk_remote_addr,
							      slot->local_addr, slot->size,
							      false, slot);
				if (result != DOCA_SUCCESS)
					goto pipeline_cleanup;

				clock_gettime(CLOCK_MONOTONIC, &slot->t_dma_submit);
				slot->state = SLOT_DMA_SUBMITTED;
				dma_submitted++;
				active_dma++;
				runtime->num_remaining_tasks++;
			}
		}

		if (dma_timer_started) {
			clock_gettime(CLOCK_MONOTONIC, &dma_batch_end);
			dma_seconds = elapsed_seconds(&dma_batch_start, &dma_batch_end);
		}

	pipeline_cleanup:
		clock_gettime(CLOCK_MONOTONIC, &total_end);
		stats->total_seconds = elapsed_seconds(&total_start, &total_end);
		stats->dma_seconds = dma_seconds;
		double storage_wall_seconds = elapsed_seconds(&pipeline.t_first_read_start, &pipeline.t_last_read_done);
		stats->io_seconds = storage_wall_seconds;
		if (stats->total_seconds > 0.0)
			stats->dma_bandwidth_gbps = (total_size / stats->total_seconds) / 1e9;
		else
			stats->dma_bandwidth_gbps = 0.0;
		if (stats->io_seconds > 0.0)
			stats->storage_bw_gbps = (total_size / stats->io_seconds) / 1e9;
		else
			stats->storage_bw_gbps = 0.0;
		if (stats->dma_seconds > 0.0)
			stats->dma_only_bw_gbps = (total_size / stats->dma_seconds) / 1e9;
		else
			stats->dma_only_bw_gbps = 0.0;

		pipeline.stop_workers = true;
		for (int i = 0; i < num_workers; i++) {
			pipeline.free_slots.push(nullptr);
		}
		for (auto &t : workers) {
			if (t.joinable())
				t.join();
		}
	}

cleanup:
	deregister_storage_transfer_segments(runtime, &dram_reg, &remote_reg);
	return result;
}

static doca_error_t process_one_segment(struct dma_runtime *runtime,
					struct doca_mmap *remote_mmap,
					uint64_t remote_addr,
					uint64_t transfer_size,
					const char *file_path,
					bool pull_from_remote,
					struct transfer_stats *stats)
{
	int fd = -1;
	doca_error_t result;

	if (runtime->backend_type == STORAGE_BACKEND_POSIX) {
		if (runtime->use_odirect && (transfer_size & 4095ULL)) {
			APP_LOG_ERROR("O_DIRECT requires transfer_size (%" PRIu64 ") to be 4096-aligned", transfer_size);
			return DOCA_ERROR_INVALID_VALUE;
		}
		if (pull_from_remote) {
			int flags = O_CREAT | O_RDWR | O_TRUNC;
			if (runtime->use_odirect)
				flags |= O_DIRECT;
			fd = open(file_path, flags, 0644);
			if (fd >= 0 && runtime->use_odirect) {
				uint64_t aligned_size = (transfer_size + 4095ULL) & ~4095ULL;
				if (ftruncate(fd, aligned_size) != 0) {
					close(fd);
					return DOCA_ERROR_IO_FAILED;
				}
			}
		} else {
			struct stat st;
			if (stat(file_path, &st) != 0)
				return DOCA_ERROR_NOT_FOUND;
			if (runtime->use_odirect) {
				if ((uint64_t)st.st_size < transfer_size)
					return DOCA_ERROR_INVALID_VALUE;
			} else {
				if ((uint64_t)st.st_size != transfer_size)
					return DOCA_ERROR_INVALID_VALUE;
			}
			int flags = O_RDONLY;
			if (runtime->use_odirect)
				flags |= O_DIRECT;
			fd = open(file_path, flags);
		}
		if (fd < 0)
			return DOCA_ERROR_IO_FAILED;
	} else if (transfer_size == 0 && !pull_from_remote) {
		return DOCA_ERROR_INVALID_VALUE;
	}

	if (pull_from_remote) {
		// Push path: keep existing logic
		result = stream_remote_and_storage(runtime,
						   remote_mmap,
						   remote_addr,
						   transfer_size,
						   pull_from_remote,
						   fd,
						   file_path,
						   stats);
	} else {
		// Pull path: use pipelined async storage read + DMA
		result = stream_pull_pipeline(runtime,
					      remote_mmap,
					      remote_addr,
					      transfer_size,
					      fd,
					      file_path,
					      stats);
	}

	if (fd >= 0)
		(void)close(fd);
	return result;
}

static doca_error_t handle_push_to_dpu(struct dma_runtime *runtime,
				       const dma_transfer_request_t *req,
				       dma_transfer_response_t *resp)
{
	struct doca_mmap *remote_mmap = NULL;
	struct transfer_stats stats;
	doca_error_t result;

	result = doca_mmap_create_from_export(NULL,
					      req->export_desc,
					      req->export_desc_len,
					      runtime->dev,
					      &remote_mmap);
	if (result != DOCA_SUCCESS)
		goto out;

	result = process_one_segment(runtime,
				     remote_mmap,
				     req->remote_addr,
				     req->transfer_size_bytes,
				     req->dpu_path,
				     true,
				     &stats);
	if (result == DOCA_SUCCESS) {
		resp->transfer_size_bytes = req->transfer_size_bytes;
		resp->dma_seconds = stats.dma_seconds;
		resp->io_seconds = stats.io_seconds;
		resp->total_seconds = stats.total_seconds;
		resp->dma_bandwidth_gbps = stats.dma_bandwidth_gbps;
		APP_LOG_INFO("[DPU] PUSH %s: %" PRIu64 " bytes, total=%.3fms, storage=%.3fms, dma=%.3fms, "
		       "e2e=%.2f GB/s, storage-only=%.2f GB/s, dma-only=%.2f GB/s (%s)",
		       req->dpu_path,
		       req->transfer_size_bytes,
		       stats.total_seconds * 1e3,
		       stats.io_seconds * 1e3,
		       stats.dma_seconds * 1e3,
		       stats.dma_bandwidth_gbps,
		       stats.storage_bw_gbps,
		       stats.dma_only_bw_gbps,
		       storage_backend_name(runtime->backend_type));
	}

out:
	if (remote_mmap != NULL)
		(void)doca_mmap_destroy(remote_mmap);
	return result;
}

static doca_error_t handle_pull_info(struct dma_runtime *runtime,
				     const dma_transfer_request_t *req,
				     dma_transfer_response_t *resp)
{
	if (runtime->backend_type == STORAGE_BACKEND_POSIX) {
		struct stat st;
		if (stat(req->dpu_path, &st) != 0)
			return DOCA_ERROR_NOT_FOUND;
		if (!S_ISREG(st.st_mode))
			return DOCA_ERROR_INVALID_VALUE;
		resp->transfer_size_bytes = (uint64_t)st.st_size;
		return DOCA_SUCCESS;
	}

	if (req->transfer_size_bytes == 0)
		return DOCA_ERROR_INVALID_VALUE;
	resp->transfer_size_bytes = req->transfer_size_bytes;
	return DOCA_SUCCESS;
}

static doca_error_t handle_pull_to_host(struct dma_runtime *runtime,
					const dma_transfer_request_t *req,
					dma_transfer_response_t *resp)
{
	struct doca_mmap *remote_mmap = NULL;
	struct transfer_stats stats;
	doca_error_t result;

	result = doca_mmap_create_from_export(NULL,
					      req->export_desc,
					      req->export_desc_len,
					      runtime->dev,
					      &remote_mmap);
	if (result != DOCA_SUCCESS)
		goto out;

	result = process_one_segment(runtime,
				     remote_mmap,
				     req->remote_addr,
				     req->transfer_size_bytes,
				     req->dpu_path,
				     false,
				     &stats);
	if (result == DOCA_SUCCESS) {
		resp->transfer_size_bytes = req->transfer_size_bytes;
		resp->dma_seconds = stats.dma_seconds;
		resp->io_seconds = stats.io_seconds;
		resp->total_seconds = stats.total_seconds;
		resp->dma_bandwidth_gbps = stats.dma_bandwidth_gbps;
		APP_LOG_INFO("[DPU] PULL %s: %" PRIu64 " bytes, total=%.3fms, storage=%.3fms, dma=%.3fms, "
		       "e2e=%.2f GB/s, storage-only=%.2f GB/s, dma-only=%.2f GB/s (%s)",
		       req->dpu_path,
		       req->transfer_size_bytes,
		       stats.total_seconds * 1e3,
		       stats.io_seconds * 1e3,
		       stats.dma_seconds * 1e3,
		       stats.dma_bandwidth_gbps,
		       stats.storage_bw_gbps,
		       stats.dma_only_bw_gbps,
		       storage_backend_name(runtime->backend_type));
	}

out:
	if (remote_mmap != NULL)
		(void)doca_mmap_destroy(remote_mmap);
	return result;
}

static doca_error_t handle_batch_push_to_dpu(struct dma_runtime *runtime,
					     const dma_batch_request_t *req,
					     dma_transfer_response_t *resp)
{
	struct doca_mmap *remote_mmap = NULL;
	struct transfer_stats seg_stats;
	doca_error_t result;
	uint64_t total_bytes = 0;
	double total_dma = 0.0, total_io = 0.0, total_time = 0.0;
	APP_LOG_DEBUG("[DPU] handle_batch_push_to_dpu: num_segments=%u export_desc_len=%u",
	       req->num_segments, req->export_desc_len);

	result = doca_mmap_create_from_export(NULL,
					      req->export_desc,
					      req->export_desc_len,
					      runtime->dev,
					      &remote_mmap);
	if (result != DOCA_SUCCESS)
		goto out;

	for (uint32_t i = 0; i < req->num_segments; ++i) {
		const dma_batch_segment_t *seg = &req->segments[i];
		APP_LOG_DEBUG("[DPU] Processing segment[%u]: remote_addr=%" PRIx64 " size=%" PRIu64 " path=%s",
		       i, seg->remote_addr, seg->transfer_size_bytes, seg->dpu_path);

		result = process_one_segment(runtime,
					     remote_mmap,
					     seg->remote_addr,
					     seg->transfer_size_bytes,
					     seg->dpu_path,
					     true,
					     &seg_stats);
		if (result != DOCA_SUCCESS)
			goto out;

		total_bytes += seg->transfer_size_bytes;
		total_dma += seg_stats.dma_seconds;
		total_io += seg_stats.io_seconds;
		total_time += seg_stats.total_seconds;

		APP_LOG_DEBUG("[DPU] BATCH-PUSH[%u] %s: %" PRIu64 " bytes, total=%.3fms, storage=%.3fms, dma=%.3fms, "
		       "e2e=%.2f GB/s, storage-only=%.2f GB/s, dma-only=%.2f GB/s (%s)",
		       i,
		       seg->dpu_path,
		       seg->transfer_size_bytes,
		       seg_stats.total_seconds * 1e3,
		       seg_stats.io_seconds * 1e3,
		       seg_stats.dma_seconds * 1e3,
		       seg_stats.dma_bandwidth_gbps,
		       seg_stats.storage_bw_gbps,
		       seg_stats.dma_only_bw_gbps,
		       storage_backend_name(runtime->backend_type));
	}

	resp->transfer_size_bytes = total_bytes;
	resp->dma_seconds = total_dma;
	resp->io_seconds = total_io;
	resp->total_seconds = total_time;
	if (total_dma > 0.0)
		resp->dma_bandwidth_gbps = ((double)total_bytes / total_dma) / 1e9;
	else
		resp->dma_bandwidth_gbps = 0.0;

out:
	if (remote_mmap != NULL)
		(void)doca_mmap_destroy(remote_mmap);
	return result;
}

static doca_error_t handle_batch_pull_to_host(struct dma_runtime *runtime,
					      const dma_batch_request_t *req,
					      dma_transfer_response_t *resp)
{
	struct doca_mmap *remote_mmap = NULL;
	struct transfer_stats seg_stats;
	doca_error_t result;
	uint64_t total_bytes = 0;
	double total_dma = 0.0, total_io = 0.0, total_time = 0.0;

	result = doca_mmap_create_from_export(NULL,
					      req->export_desc,
					      req->export_desc_len,
					      runtime->dev,
					      &remote_mmap);
	if (result != DOCA_SUCCESS)
		goto out;

	for (uint32_t i = 0; i < req->num_segments; ++i) {
		const dma_batch_segment_t *seg = &req->segments[i];

		result = process_one_segment(runtime,
					     remote_mmap,
					     seg->remote_addr,
					     seg->transfer_size_bytes,
					     seg->dpu_path,
					     false,
					     &seg_stats);
		if (result != DOCA_SUCCESS)
			goto out;

		total_bytes += seg->transfer_size_bytes;
		total_dma += seg_stats.dma_seconds;
		total_io += seg_stats.io_seconds;
		total_time += seg_stats.total_seconds;

		APP_LOG_DEBUG("[DPU] BATCH-PULL[%u] %s: %" PRIu64 " bytes, total=%.3fms, storage=%.3fms, dma=%.3fms, "
		       "e2e=%.2f GB/s, storage-only=%.2f GB/s, dma-only=%.2f GB/s (%s)",
		       i,
		       seg->dpu_path,
		       seg->transfer_size_bytes,
		       seg_stats.total_seconds * 1e3,
		       seg_stats.io_seconds * 1e3,
		       seg_stats.dma_seconds * 1e3,
		       seg_stats.dma_bandwidth_gbps,
		       seg_stats.storage_bw_gbps,
		       seg_stats.dma_only_bw_gbps,
		       storage_backend_name(runtime->backend_type));
	}

	resp->transfer_size_bytes = total_bytes;
	resp->dma_seconds = total_dma;
	resp->io_seconds = total_io;
	resp->total_seconds = total_time;
	if (total_dma > 0.0)
		resp->dma_bandwidth_gbps = ((double)total_bytes / total_dma) / 1e9;
	else
		resp->dma_bandwidth_gbps = 0.0;

out:
	if (remote_mmap != NULL)
		(void)doca_mmap_destroy(remote_mmap);
	return result;
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s -p <DPU_DMA_PCI> [-r rep_pci] [-m stage_mib] [-c chunk_mib] [-s storage_chunk_mib] [-q queue_depth] [-w workers] [-S service] [-P port] [-b backend] [-T] [-d]\n"
		"  -b   Storage backend: posix|xdfs|xdfs_kv (default: posix)\n"
		"  -c   DMA chunk size in MiB (default: max_dma_size)\n"
		"  -s   Storage I/O chunk size in MiB (default: same as -c)\n"
		"  -w   Number of storage worker threads (default: 4)\n"
		"  -d   Use O_DIRECT for POSIX storage I/O\n"
		"  -T   Use TCP control channel instead of COMCH (listens on port %u)\n"
		"  -P   TCP port to listen on when using -T (default: %u)\n"
		"  --version   Show version and exit\n",
		prog, DMA_TRANSFER_PORT, DMA_TRANSFER_PORT);
}

int main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--version") == 0) {
		printf("%s\n", DOCA_DMA_PROXY_VERSION);
		return EXIT_SUCCESS;
	}

	struct dma_runtime runtime;
	const char *pci_addr = NULL;
	const char *rep_pci_addr = NULL;
	const char *service_name = DEFAULT_SERVICE_NAME;
	const char *backend_name = "posix";
	uint64_t stage_mib = DEFAULT_STAGE_MIB;
	uint64_t chunk_mib = 0;
	uint64_t storage_chunk_mib = 0;
	uint32_t queue_depth = DEFAULT_QUEUE_DEPTH;
	int num_workers = 4;
	storage_backend_type backend_type = STORAGE_BACKEND_POSIX;
	int use_odirect = 0;
	int use_tcp = 0;
	uint16_t port = DMA_TRANSFER_PORT;
	struct ctrl_channel *ch = NULL;
	int opt;
	doca_error_t result;

	while ((opt = getopt(argc, argv, "p:r:m:c:s:q:w:S:P:b:Tdh")) != -1) {
		switch (opt) {
		case 'p':
			pci_addr = optarg;
			break;
		case 'r':
			rep_pci_addr = optarg;
			break;
		case 'm':
			stage_mib = strtoull(optarg, NULL, 10);
			break;
		case 'c':
			chunk_mib = strtoull(optarg, NULL, 10);
			break;
		case 's':
			storage_chunk_mib = strtoull(optarg, NULL, 10);
			break;
		case 'q':
			queue_depth = (uint32_t)strtoul(optarg, NULL, 10);
			break;
		case 'w':
			num_workers = (int)strtol(optarg, NULL, 10);
			break;
		case 'S':
			service_name = optarg;
			break;
		case 'P':
			port = (uint16_t)strtoul(optarg, NULL, 10);
			break;
		case 'b':
			backend_name = optarg;
			break;
		case 'T':
			use_tcp = 1;
			break;
		case 'd':
			use_odirect = 1;
			break;
		case 'h':
		default:
			usage(argv[0]);
			return opt == 'h' ? EXIT_SUCCESS : EXIT_FAILURE;
		}
	}

	if (pci_addr == NULL || stage_mib == 0 || queue_depth == 0) {
		usage(argv[0]);
		return EXIT_FAILURE;
	}
	result = parse_storage_backend(backend_name, &backend_type);
	if (result != DOCA_SUCCESS) {
		APP_LOG_ERROR("Unsupported backend '%s'", backend_name);
		usage(argv[0]);
		return EXIT_FAILURE;
	}

	print_doca_dma_devices();
	result = create_runtime(&runtime,
				pci_addr,
				stage_mib * 1024ULL * 1024ULL,
				chunk_mib * 1024ULL * 1024ULL,
				storage_chunk_mib * 1024ULL * 1024ULL,
				num_workers,
				queue_depth,
				backend_type,
				use_odirect != 0);
	if (result != DOCA_SUCCESS) {
		APP_LOG_ERROR("Failed to initialize DMA runtime: %s", doca_error_get_descr(result));
		return EXIT_FAILURE;
	}

	/* Validate storage_chunk_size constraints */
	if (runtime.storage_chunk_size == 0)
		runtime.storage_chunk_size = runtime.chunk_size;
	if (runtime.use_odirect) {
		runtime.storage_chunk_size &= ~(4096ULL - 1);
		if (runtime.storage_chunk_size == 0) {
			APP_LOG_ERROR("Error: storage_chunk_size too small or misaligned for O_DIRECT");
			return EXIT_FAILURE;
		}
	}
	if (runtime.storage_chunk_size % runtime.chunk_size != 0) {
		APP_LOG_ERROR("Error: storage_chunk_size (%zu) must be multiple of chunk_size (%zu)",
			runtime.storage_chunk_size, runtime.chunk_size);
		return EXIT_FAILURE;
	}
	if (runtime.storage_chunk_size / runtime.chunk_size > runtime.queue_depth) {
		APP_LOG_ERROR("Error: storage_chunk_size/chunk_size (%zu) > queue_depth (%u)",
			runtime.storage_chunk_size / runtime.chunk_size, runtime.queue_depth);
		return EXIT_FAILURE;
	}

	APP_LOG_INFO("===========================================");
	APP_LOG_INFO("  Minimal DPU DMA Copy Server  %s         ", DOCA_DMA_PROXY_VERSION);
	APP_LOG_INFO("===========================================");
	APP_LOG_INFO("[DPU] PCI: %s", pci_addr);
	APP_LOG_INFO("[DPU] Stage buffer: %" PRIu64 " MiB", stage_mib);
	APP_LOG_INFO("[DPU] Storage backend: %s", storage_backend_name(runtime.backend_type));
	APP_LOG_INFO("[DPU] Max DMA chunk supported by device: %" PRIu64 " bytes", runtime.max_dma_size);
	APP_LOG_INFO("[DPU] DMA chunk size: %" PRIu64 " bytes, storage chunk size: %zu bytes, queue depth: %u, workers: %d, odirect: %s",
	       runtime.chunk_size, runtime.storage_chunk_size, runtime.queue_depth, runtime.num_workers,
	       runtime.use_odirect ? "on" : "off");

	if (use_tcp) {
		result = ctrl_channel_tcp_server_create(port, &ch);
		if (result != DOCA_SUCCESS) {
			APP_LOG_ERROR("Failed to create TCP server: %s", doca_error_get_descr(result));
			destroy_runtime(&runtime);
			return EXIT_FAILURE;
		}
		APP_LOG_INFO("[DPU] Waiting for TCP client on port %u", port);
	} else {
		result = ctrl_channel_comch_server_create(service_name, pci_addr, rep_pci_addr, &ch);
		if (result != DOCA_SUCCESS) {
			APP_LOG_ERROR("Failed to create Comch server: %s", doca_error_get_descr(result));
			destroy_runtime(&runtime);
			return EXIT_FAILURE;
		}
		APP_LOG_INFO("[DPU] Waiting for Comch client on service '%s'", service_name);
	}
	for (;;) {
		(void)ctrl_channel_wait_for_connection(ch);
		APP_LOG_INFO("[DPU] Client connected");

		for (;;) {
			uint8_t req_buffer[65536];
			dma_transfer_response_t resp;
			uint32_t msg_len = 0;
			uint32_t magic = 0;
			uint32_t version = 0;
			uint32_t type = 0;

			result = ctrl_channel_wait_for_message(ch, req_buffer, sizeof(req_buffer), &msg_len);
			if (result != DOCA_SUCCESS)
				break;
			if (msg_len < sizeof(uint32_t) * 3)
				break;

			magic = ((uint32_t *)req_buffer)[0];
			version = ((uint32_t *)req_buffer)[1];
			type = ((uint32_t *)req_buffer)[2];

			if (magic != DMA_TRANSFER_MAGIC || version != DMA_TRANSFER_VERSION)
				break;

			memset(&resp, 0, sizeof(resp));
			resp.magic = DMA_TRANSFER_MAGIC;
			resp.version = DMA_TRANSFER_VERSION;
			resp.request_id = ((dma_transfer_request_t *)req_buffer)->request_id;
			resp.status = 0;
			resp.error_code = 0;

			switch (type) {
			case DMA_REQ_PUSH_TO_DPU:
				if (msg_len != sizeof(dma_transfer_request_t)) {
					result = DOCA_ERROR_INVALID_VALUE;
					break;
				}
				result = handle_push_to_dpu(&runtime, (dma_transfer_request_t *)req_buffer, &resp);
				break;
			case DMA_REQ_PULL_INFO:
				if (msg_len != sizeof(dma_transfer_request_t)) {
					result = DOCA_ERROR_INVALID_VALUE;
					break;
				}
				result = handle_pull_info(&runtime, (dma_transfer_request_t *)req_buffer, &resp);
				break;
			case DMA_REQ_PULL_TO_HOST:
				if (msg_len != sizeof(dma_transfer_request_t)) {
					result = DOCA_ERROR_INVALID_VALUE;
					break;
				}
				result = handle_pull_to_host(&runtime, (dma_transfer_request_t *)req_buffer, &resp);
				break;
			case DMA_REQ_BATCH_PUSH:
				if (msg_len < offsetof(dma_batch_request_t, segments)) {
					result = DOCA_ERROR_INVALID_VALUE;
					break;
				}
				result = handle_batch_push_to_dpu(&runtime, (dma_batch_request_t *)req_buffer, &resp);
				break;
			case DMA_REQ_BATCH_PULL:
				if (msg_len < offsetof(dma_batch_request_t, segments)) {
					result = DOCA_ERROR_INVALID_VALUE;
					break;
				}
				result = handle_batch_pull_to_host(&runtime, (dma_batch_request_t *)req_buffer, &resp);
				break;
			default:
				result = DOCA_ERROR_INVALID_VALUE;
				break;
			}

			resp.status = result == DOCA_SUCCESS ? 0U : 1U;
			resp.error_code = (uint32_t)result;
			result = ctrl_channel_send(ch, &resp, sizeof(resp));
			if (result != DOCA_SUCCESS)
				break;
			(void)ctrl_channel_progress(ch);
		}

		APP_LOG_INFO("[DPU] Client disconnected, waiting for next connection...");
		(void)ctrl_channel_progress(ch);
	}

	ctrl_channel_destroy(ch);
	destroy_runtime(&runtime);
	return EXIT_SUCCESS;
}
