#pragma once

#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct desktop_gpu desktop_gpu;
typedef struct desktop_gpu_context desktop_gpu_context;
typedef struct desktop_gpu_resource desktop_gpu_resource;

typedef struct desktop_gpu_capabilities {
  const char *device;
  const void *capset;
  size_t capset_size;
  uint32_t capset_version;
  uint32_t blob_alignment;
  uint32_t max_timelines;
  uint64_t aperture_size;
} desktop_gpu_capabilities;

Export desktop_gpu *desktop_gpu_open(void);
Export void desktop_gpu_close(desktop_gpu *gpu);
Export int desktop_gpu_get_capabilities(desktop_gpu *gpu, desktop_gpu_capabilities *capabilities);

Export desktop_gpu_context *desktop_gpu_context_create(desktop_gpu *gpu, const char *name,
                                                       uint32_t timelines);
Export void desktop_gpu_context_destroy(desktop_gpu_context *context);
Export int desktop_gpu_submit(desktop_gpu_context *context, const void *command, size_t size,
                              uint32_t timeline, const uint64_t *dependencies,
                              size_t dependency_count, uint64_t *completion);

Export desktop_gpu_resource *desktop_gpu_resource_create(desktop_gpu_context *context,
                                                         uint32_t memory, uint32_t flags,
                                                         uint64_t blob_id, uint64_t size);
Export void desktop_gpu_resource_destroy(desktop_gpu_resource *resource);
Export uint32_t desktop_gpu_resource_command_id(const desktop_gpu_resource *resource);
Export void *desktop_gpu_resource_map(desktop_gpu_resource *resource, void *address, size_t *size);
Export int desktop_gpu_resource_unmap(desktop_gpu_resource *resource);

// Transfers ownership of cache lines between the guest CPU and an external GPU renderer.
Export int desktop_gpu_mapping_writeback(const void *address, size_t size);
Export int desktop_gpu_mapping_invalidate(void *address, size_t size);

#ifdef __cplusplus
}
#endif
