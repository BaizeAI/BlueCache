#ifndef DPU_RUNTIME_HPP
#define DPU_RUNTIME_HPP

#include <doca_buf.h>
#include <doca_buf_inventory.h>
#include <doca_ctx.h>
#include <doca_dev.h>
#include <doca_dma.h>
#include <doca_error.h>
#include <doca_mmap.h>
#include <doca_pe.h>
#include <nixl.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// C++ headers for pipeline support
#include <queue>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <vector>

enum storage_backend_type {
	STORAGE_BACKEND_POSIX = 0,
	STORAGE_BACKEND_XDFS = 1,
	STORAGE_BACKEND_XDFS_KV = 2,
};

class storage_backend;

typedef struct dma_slot {
	struct doca_buf *src_buf;
	struct doca_buf *dst_buf;
	struct doca_dma_task_memcpy *task;
	doca_error_t task_result;
	size_t size;
	void *local_addr;
	uint64_t file_offset;
} dma_slot;

// ====== Pipeline slot state ======
typedef enum {
	SLOT_IDLE = 0,
	SLOT_READ_IN_PROGRESS,
	SLOT_READY_FOR_DMA,
	SLOT_DMA_SUBMITTED,
	SLOT_DMA_DONE
} slot_state_t;

// ====== Extended DMA slot for pipeline ======
typedef struct pipeline_slot {
	struct dma_slot base;
	slot_state_t state;
	uint64_t file_offset;
	size_t size;
	void *local_addr;
	int fd;
	char object_key[256];
	uint32_t chunk_id;
	// End-to-end timing
	struct timespec t_read_start;
	struct timespec t_read_done;
	struct timespec t_dma_submit;
	struct timespec t_dma_done;
} pipeline_slot_t;

// ====== Thread-safe blocking queue ======
template <typename T>
class BlockingQueue {
public:
	void push(const T& item) {
		{
			std::unique_lock<std::mutex> lock(mutex_);
			queue_.push(item);
		}
		cv_.notify_one();
	}

	bool pop(T& item, int timeout_ms = 100) {
		std::unique_lock<std::mutex> lock(mutex_);
		if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
		                  [this] { return !queue_.empty() || stop_; })) {
			return false;
		}
		if (queue_.empty()) return false;
		item = queue_.front();
		queue_.pop();
		return true;
	}

	bool try_pop(T& item) {
		std::lock_guard<std::mutex> lock(mutex_);
		if (queue_.empty()) return false;
		item = queue_.front();
		queue_.pop();
		return true;
	}

	size_t size() {
		std::lock_guard<std::mutex> lock(mutex_);
		return queue_.size();
	}

	void stop() {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			stop_ = true;
		}
		cv_.notify_all();
	}

private:
	std::queue<T> queue_;
	std::mutex mutex_;
	std::condition_variable cv_;
	bool stop_ = false;
};

typedef struct dma_runtime {
	struct doca_dev *dev;
	struct doca_dma *dma;
	struct doca_ctx *ctx;
	struct doca_pe *pe;
	struct doca_buf_inventory *buf_inv;
	struct doca_mmap *local_mmap;
	void *stage_buffer;
	uint64_t stage_size;
	uint64_t max_dma_size;
	uint64_t chunk_size;
	uint64_t storage_chunk_size;
	uint32_t queue_depth;
	int num_workers;
	size_t num_remaining_tasks;
	bool owns_dev;
	storage_backend_type backend_type;
	storage_backend *storage_backend_impl;
	nixlAgent *nixl_agent;
	nixlBackendH *nixl_storage_backend;
	nixl_opt_args_t nixl_opt_args;
	bool nixl_initialized;
	bool use_odirect;

	// ====== Pipeline support ======
	pipeline_slot_t *slot_pool;
	std::mutex *nixl_mutex;
} dma_runtime;

#endif
