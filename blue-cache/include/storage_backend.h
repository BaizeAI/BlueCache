#ifndef DMA_STORAGE_BACKEND_H
#define DMA_STORAGE_BACKEND_H

#ifdef __cplusplus

#include <doca_error.h>
#include <nixl_descriptors.h>
#include <nixl_params.h>

#include "dpu_runtime.hpp"

class storage_backend {
public:
	virtual ~storage_backend() = default;

	virtual const char *plugin_name() const = 0;
	virtual nixl_mem_t remote_segment() const = 0;
	virtual const char *remote_segment_name() const = 0;
	virtual void apply_plugin_params(nixl_b_params_t *params) const = 0;

	virtual doca_error_t register_transfer_segments(dma_runtime *runtime,
							nixl_reg_dlist_t *dram_reg,
							nixl_reg_dlist_t *remote_reg,
							int fd,
							const char *file_path,
							uint64_t total_size) = 0;
	virtual void deregister_transfer_segments(dma_runtime *runtime,
						  nixl_reg_dlist_t *dram_reg,
						  nixl_reg_dlist_t *remote_reg) = 0;
	virtual doca_error_t transfer_chunk(dma_runtime *runtime,
					    int fd,
					    uint64_t file_offset,
					    void *local_addr,
					    size_t size,
					    bool write_to_file,
					    double *io_seconds) = 0;
};

doca_error_t parse_storage_backend(const char *name, storage_backend_type *backend_type);

const char *storage_backend_name(storage_backend_type backend_type);

nixl_mem_t storage_backend_remote_segment(const dma_runtime *runtime);

doca_error_t create_storage_backend_runtime(dma_runtime *runtime);

doca_error_t register_storage_transfer_segments(dma_runtime *runtime,
						nixl_reg_dlist_t *dram_reg,
						nixl_reg_dlist_t *remote_reg,
						int fd,
						const char *file_path,
						uint64_t total_size);

void deregister_storage_transfer_segments(dma_runtime *runtime,
					  nixl_reg_dlist_t *dram_reg,
					  nixl_reg_dlist_t *remote_reg);

doca_error_t transfer_storage_chunk_with_nixl(dma_runtime *runtime,
					      int fd,
					      uint64_t file_offset,
					      void *local_addr,
					      size_t size,
					      bool write_to_file,
					      double *io_seconds);

#endif /* __cplusplus */

#endif
