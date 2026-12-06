/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

#include "util/cache_ops.h"
#include "util/list.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "virtio/virtio-gpu/venus_hw.h"
#include "vn_renderer_internal.h"

#include <gpu/native.h>

#include <stdatomic.h>

#define DESKTOP_PCI_VENDOR_ID 0x1af4
#define DESKTOP_PCI_DEVICE_ID 0x1050
#define DESKTOP_BLOB_MEMORY_HOST3D 2
#define DESKTOP_BLOB_MAPPABLE 1
#define DESKTOP_BLOB_SHAREABLE 2

/* The handle types memory is exported as: libgpu's descriptor stands for a dma-buf. */
#define DESKTOP_EXPORTABLE_HANDLES                                                                 \
  (VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT | VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT)

/* The longest a wait blocks on GPU progress before rechecking. A sync can also be written by
 * the CPU, which changes nothing the driver's progress page reports, so a wait for such a value
 * finds it at the next recheck. */
#define DESKTOP_WAIT_SLICE_NS 2000000ull

struct desktop_renderer {
  struct vn_renderer base;
  struct vn_instance *instance;
  desktop_gpu *gpu;
  desktop_gpu_context *context;
  struct desktop_gpu_capabilities capabilities;
  struct vn_renderer_shmem_cache shmem_cache;

  /* Submissions whose syncs are set once the driver reports them complete. Guarded by
   * pending_lock, as is each sync's membership in them. */
  simple_mtx_t pending_lock;
  struct list_head pending;
  bool lost;
};

struct desktop_sync;

/* One submission's sync updates, waiting for it to complete. */
struct desktop_pending {
  struct list_head link;
  uint32_t timeline;
  uint64_t completion;
  uint32_t count;
  struct desktop_sync **syncs;
  uint64_t *values;
};

struct desktop_shmem {
  struct vn_renderer_shmem base;
  desktop_gpu_resource *resource;
};

struct desktop_bo {
  struct vn_renderer_bo base;
  desktop_gpu_resource *resource;
  bool mappable;
  /* Of a memory type with VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, as Venus gives it. */
  bool coherent;
  /* Made for memory the application may export, which desktop_bo_export gives a descriptor for. */
  bool shareable;
};

struct desktop_sync {
  struct vn_renderer_sync base;
  atomic_uint_fast64_t value;
};

static size_t desktop_aligned_size(const struct desktop_renderer *renderer, size_t size) {
  const size_t alignment = renderer->capabilities.blob_alignment;
  if (!alignment || size > SIZE_MAX - (alignment - 1))
    return 0;
  return (size + alignment - 1) & ~(alignment - 1);
}

/* Raises a sync to a completed submission's value. Submissions from different threads can
 * complete in either order, and a sync's value only moves forward except by reset or write. */
static void desktop_sync_raise(struct desktop_sync *sync, uint64_t value) {
  uint_fast64_t current = atomic_load_explicit(&sync->value, memory_order_relaxed);
  while (current < value &&
         !atomic_compare_exchange_weak_explicit(&sync->value, &current, value, memory_order_release,
                                                memory_order_relaxed))
    ;
}

/* Applies the sync values of every submission that has completed. Returns false once the
 * context is lost. */
static bool desktop_retire(struct desktop_renderer *desktop) {
  simple_mtx_lock(&desktop->pending_lock);
  list_for_each_entry_safe(struct desktop_pending, pending, &desktop->pending, link) {
    const int completed =
        desktop_gpu_completed(desktop->context, pending->timeline, pending->completion);
    if (completed < 0) {
      desktop->lost = true;
      break;
    }
    if (!completed)
      continue;

    for (uint32_t i = 0; i < pending->count; i++) {
      if (pending->syncs[i])
        desktop_sync_raise(pending->syncs[i], pending->values[i]);
    }
    list_del(&pending->link);
    free(pending);
  }
  const bool lost = desktop->lost;
  simple_mtx_unlock(&desktop->pending_lock);
  return !lost;
}

/* Returns once the command is queued. Its syncs are set by desktop_retire once the GPU has
 * finished it. */
static VkResult desktop_submit(struct vn_renderer *renderer,
                               const struct vn_renderer_submit_batch *batch) {
  struct desktop_renderer *desktop = (struct desktop_renderer *)renderer;
  if (desktop->lost)
    return VK_ERROR_DEVICE_LOST;

  /* A batch of syncs alone follows no queued work, so they are set at once. */
  if (!batch->cs_size) {
    for (uint32_t i = 0; i < batch->sync_count; i++) {
      struct desktop_sync *sync = (struct desktop_sync *)batch->syncs[i];
      atomic_store_explicit(&sync->value, batch->sync_values[i], memory_order_release);
    }
    return VK_SUCCESS;
  }

  struct desktop_pending *pending = NULL;
  if (batch->sync_count) {
    pending = malloc(sizeof(*pending) +
                     batch->sync_count * (sizeof(*pending->syncs) + sizeof(*pending->values)));
    if (!pending)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
    pending->timeline = batch->ring_idx;
    pending->count = batch->sync_count;
    pending->values = (uint64_t *)(pending + 1);
    pending->syncs = (struct desktop_sync **)(pending->values + batch->sync_count);
    for (uint32_t i = 0; i < batch->sync_count; i++) {
      pending->syncs[i] = (struct desktop_sync *)batch->syncs[i];
      pending->values[i] = batch->sync_values[i];
    }
  }

  /* Queued without the lock, so other threads' submits and waits proceed meanwhile. Recorded
   * after: a submission that completes first is found complete at the next retire. */
  uint64_t completion = 0;
  if (desktop_gpu_submit(desktop->context, batch->cs_data, batch->cs_size, batch->ring_idx, NULL, 0,
                         &completion)) {
    free(pending);
    return VK_ERROR_DEVICE_LOST;
  }

  if (pending) {
    pending->completion = completion;
    simple_mtx_lock(&desktop->pending_lock);
    list_addtail(&pending->link, &desktop->pending);
    simple_mtx_unlock(&desktop->pending_lock);
  }
  return VK_SUCCESS;
}

static bool desktop_wait_ready(const struct vn_renderer_wait *wait) {
  bool ready = !wait->wait_any;
  for (uint32_t i = 0; i < wait->sync_count; i++) {
    const struct desktop_sync *sync = (const struct desktop_sync *)wait->syncs[i];
    const bool signaled =
        atomic_load_explicit(&sync->value, memory_order_acquire) >= wait->sync_values[i];
    ready = wait->wait_any ? ready || signaled : ready && signaled;
  }
  return ready;
}

static VkResult desktop_wait(struct vn_renderer *renderer, const struct vn_renderer_wait *wait) {
  struct desktop_renderer *desktop = (struct desktop_renderer *)renderer;
  if (!wait->sync_count)
    return VK_SUCCESS;

  const uint64_t start = os_time_get_nano();
  for (;;) {
    /* Read before checking, so a completion after the check changes it and ends the wait. */
    const uint32_t generation = desktop_gpu_progress_generation(desktop->context);
    if (!desktop_retire(desktop))
      return VK_ERROR_DEVICE_LOST;
    if (desktop_wait_ready(wait))
      return VK_SUCCESS;

    uint64_t slice = DESKTOP_WAIT_SLICE_NS;
    if (wait->timeout != UINT64_MAX) {
      const uint64_t elapsed = os_time_get_nano() - start;
      if (elapsed >= wait->timeout)
        return VK_TIMEOUT;
      if (wait->timeout - elapsed < slice)
        slice = wait->timeout - elapsed;
    }
    desktop_gpu_wait_progress(desktop->context, generation, slice);
  }
}

static VkResult desktop_sync_create(struct vn_renderer *renderer, uint64_t initial_value,
                                    struct vn_renderer_sync **out_sync) {
  (void)renderer;
  struct desktop_sync *sync = calloc(1, sizeof(*sync));
  if (!sync)
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  atomic_init(&sync->value, initial_value);
  *out_sync = &sync->base;
  return VK_SUCCESS;
}

static void desktop_sync_destroy(struct vn_renderer *renderer, struct vn_renderer_sync *sync) {
  struct desktop_renderer *desktop = (struct desktop_renderer *)renderer;
  simple_mtx_lock(&desktop->pending_lock);
  list_for_each_entry(struct desktop_pending, pending, &desktop->pending, link) {
    for (uint32_t i = 0; i < pending->count; i++) {
      if (pending->syncs[i] == (struct desktop_sync *)sync)
        pending->syncs[i] = NULL;
    }
  }
  simple_mtx_unlock(&desktop->pending_lock);
  free(sync);
}

static VkResult desktop_sync_reset(struct vn_renderer *renderer, struct vn_renderer_sync *sync) {
  (void)renderer;
  struct desktop_sync *desktop = (struct desktop_sync *)sync;
  atomic_store_explicit(&desktop->value, 0, memory_order_release);
  return VK_SUCCESS;
}

static VkResult desktop_sync_read(struct vn_renderer *renderer, struct vn_renderer_sync *sync,
                                  uint64_t *value) {
  if (!desktop_retire((struct desktop_renderer *)renderer))
    return VK_ERROR_DEVICE_LOST;
  const struct desktop_sync *desktop = (const struct desktop_sync *)sync;
  *value = atomic_load_explicit(&desktop->value, memory_order_acquire);
  return VK_SUCCESS;
}

static VkResult desktop_sync_write(struct vn_renderer *renderer, struct vn_renderer_sync *sync,
                                   uint64_t value) {
  (void)renderer;
  struct desktop_sync *desktop = (struct desktop_sync *)sync;
  atomic_store_explicit(&desktop->value, value, memory_order_release);
  return VK_SUCCESS;
}

/* Writes back, or discards, the lines of a mapped range for vkFlushMappedMemoryRanges and
 * vkInvalidateMappedMemoryRanges. On x86-64 the system calls libgpu's cache operations make do
 * nothing, since devices there snoop the processor's caches. The host's GPU may not snoop memory
 * whose type is not coherent, as tools/mesa-port.py makes ANV's cached types, so its lines are
 * flushed here, which needs no system call. */
static void desktop_bo_maintain(const struct desktop_bo *bo, VkDeviceSize offset, VkDeviceSize size,
                                bool invalidate) {
  if (!size)
    return;
  char *start = (char *)bo->base.mmap_ptr + offset;
#if DETECT_ARCH_X86_64
  if (bo->coherent)
    return;
  if (invalidate)
    util_flush_inval_range(start, size);
  else
    util_flush_range(start, size);
#else
  if (invalidate)
    desktop_gpu_mapping_invalidate(start, size);
  else
    desktop_gpu_mapping_writeback(start, size);
#endif
}

static void desktop_bo_flush(struct vn_renderer *renderer, struct vn_renderer_bo *bo,
                             VkDeviceSize offset, VkDeviceSize size) {
  (void)renderer;
  if (!bo->mmap_ptr || offset > bo->mmap_size)
    return;
  if (size == VK_WHOLE_SIZE || size > bo->mmap_size - offset)
    size = bo->mmap_size - offset;
  desktop_bo_maintain((const struct desktop_bo *)bo, offset, size, false);
}

static void desktop_bo_invalidate(struct vn_renderer *renderer, struct vn_renderer_bo *bo,
                                  VkDeviceSize offset, VkDeviceSize size) {
  (void)renderer;
  if (!bo->mmap_ptr || offset > bo->mmap_size)
    return;
  if (size == VK_WHOLE_SIZE || size > bo->mmap_size - offset)
    size = bo->mmap_size - offset;
  desktop_bo_maintain((const struct desktop_bo *)bo, offset, size, true);
}

static void *desktop_bo_map(struct vn_renderer *renderer, struct vn_renderer_bo *_bo,
                            void *placed_address) {
  (void)renderer;
  struct desktop_bo *bo = (struct desktop_bo *)_bo;
  if (!bo->base.mmap_ptr && bo->mappable) {
    size_t size = 0;
    bo->base.mmap_ptr = desktop_gpu_resource_map(bo->resource, placed_address, &size);
    if (bo->base.mmap_ptr)
      bo->base.mmap_size = size;
  }
  return bo->base.mmap_ptr;
}

/* A descriptor standing for the blob, the DesktopOS form of a dma-buf, which another connection to
 * the driver imports, as the display's WSI does to present a swapchain image. */
static int desktop_bo_export(struct vn_renderer *renderer, struct vn_renderer_bo *_bo) {
  (void)renderer;
  struct desktop_bo *bo = (struct desktop_bo *)_bo;
  int descriptor = -1;
  if (!bo->shareable || desktop_gpu_resource_export(bo->resource, &descriptor))
    return -1;
  return descriptor;
}

/* No sync files: submissions complete through the progress page, and nothing waits implicitly. */
static int desktop_bo_export_sync_file(struct vn_renderer *renderer, struct vn_renderer_bo *bo) {
  (void)renderer;
  (void)bo;
  return -1;
}

static bool desktop_bo_destroy(struct vn_renderer *renderer, struct vn_renderer_bo *_bo) {
  (void)renderer;
  struct desktop_bo *bo = (struct desktop_bo *)_bo;
  desktop_gpu_resource_destroy(bo->resource);
  free(bo);
  return true;
}

static VkResult desktop_bo_create_from_device_memory(
    struct vn_renderer *renderer, struct vn_renderer_submit_batch *batch, VkDeviceSize size,
    vn_object_id memory_id, VkMemoryPropertyFlags flags,
    VkExternalMemoryHandleTypeFlags external_handles, struct vn_renderer_bo **out_bo) {
  struct desktop_renderer *desktop = (struct desktop_renderer *)renderer;
  if (external_handles & ~DESKTOP_EXPORTABLE_HANDLES)
    return VK_ERROR_INVALID_EXTERNAL_HANDLE;
  if (batch) {
    const VkResult result = desktop_submit(renderer, batch);
    if (result != VK_SUCCESS)
      return result;
  }

  const size_t allocation_size = desktop_aligned_size(desktop, size);
  if (!allocation_size)
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  const bool mappable = flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
  const bool shareable = external_handles != 0;
  desktop_gpu_resource *resource = desktop_gpu_resource_create(
      desktop->context, DESKTOP_BLOB_MEMORY_HOST3D,
      (mappable ? DESKTOP_BLOB_MAPPABLE : 0) | (shareable ? DESKTOP_BLOB_SHAREABLE : 0), memory_id,
      allocation_size);
  if (!resource)
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;

  struct desktop_bo *bo = calloc(1, sizeof(*bo));
  if (!bo) {
    desktop_gpu_resource_destroy(resource);
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
  bo->base.refcount = VN_REFCOUNT_INIT(1);
  bo->base.res_id = desktop_gpu_resource_command_id(resource);
  bo->base.mmap_size = allocation_size;
  bo->resource = resource;
  bo->mappable = mappable;
  bo->coherent = flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  bo->shareable = shareable;
  *out_bo = &bo->base;
  return VK_SUCCESS;
}

static void desktop_shmem_destroy_now(struct vn_renderer *renderer,
                                      struct vn_renderer_shmem *_shmem) {
  (void)renderer;
  struct desktop_shmem *shmem = (struct desktop_shmem *)_shmem;
  desktop_gpu_resource_destroy(shmem->resource);
  free(shmem);
}

static void desktop_shmem_destroy(struct vn_renderer *renderer, struct vn_renderer_shmem *shmem) {
  struct desktop_renderer *desktop = (struct desktop_renderer *)renderer;
  if (!vn_renderer_shmem_cache_add(&desktop->shmem_cache, shmem))
    desktop_shmem_destroy_now(renderer, shmem);
}

static struct vn_renderer_shmem *desktop_shmem_create(struct vn_renderer *renderer, size_t size) {
  struct desktop_renderer *desktop = (struct desktop_renderer *)renderer;
  struct vn_renderer_shmem *cached = vn_renderer_shmem_cache_get(&desktop->shmem_cache, size);
  if (cached) {
    cached->refcount = VN_REFCOUNT_INIT(1);
    return cached;
  }

  const size_t allocation_size = desktop_aligned_size(desktop, size);
  if (!allocation_size)
    return NULL;
  desktop_gpu_resource *resource = desktop_gpu_resource_create(
      desktop->context, DESKTOP_BLOB_MEMORY_HOST3D, DESKTOP_BLOB_MAPPABLE, 0, allocation_size);
  if (!resource)
    return NULL;

  size_t mapped_size = 0;
  void *mapping = desktop_gpu_resource_map(resource, NULL, &mapped_size);
  if (!mapping) {
    desktop_gpu_resource_destroy(resource);
    return NULL;
  }

  struct desktop_shmem *shmem = calloc(1, sizeof(*shmem));
  if (!shmem) {
    desktop_gpu_resource_destroy(resource);
    return NULL;
  }
  shmem->base.refcount = VN_REFCOUNT_INIT(1);
  shmem->base.res_id = desktop_gpu_resource_command_id(resource);
  shmem->base.mmap_size = mapped_size;
  shmem->base.mmap_ptr = mapping;
  shmem->resource = resource;
  return &shmem->base;
}

static void desktop_init_renderer_info(struct desktop_renderer *desktop) {
  struct vn_renderer_info *info = &desktop->base.info;
  const struct virgl_renderer_capset_venus *capset = desktop->capabilities.capset;

  info->pci.vendor_id = DESKTOP_PCI_VENDOR_ID;
  info->pci.device_id = DESKTOP_PCI_DEVICE_ID;
  info->has_dma_buf_import = false;
  info->has_external_sync = false;
  info->has_timeline_sync = true;
  info->has_implicit_fencing = false;
  info->has_guest_vram = false;
  info->max_timeline_count = desktop->capabilities.max_timelines;
  info->wire_format_version = capset->wire_format_version;
  info->vk_xml_version = capset->vk_xml_version;
  info->vk_ext_command_serialization_spec_version =
      capset->vk_ext_command_serialization_spec_version;
  info->vk_mesa_venus_protocol_spec_version = capset->vk_mesa_venus_protocol_spec_version;
  STATIC_ASSERT(sizeof(info->vk_extension_mask) >= sizeof(capset->vk_extension_mask1));
  memcpy(info->vk_extension_mask, capset->vk_extension_mask1, sizeof(capset->vk_extension_mask1));
}

static void desktop_destroy(struct vn_renderer *renderer, const VkAllocationCallbacks *alloc) {
  struct desktop_renderer *desktop = (struct desktop_renderer *)renderer;
  list_for_each_entry_safe(struct desktop_pending, pending, &desktop->pending, link) free(pending);
  simple_mtx_destroy(&desktop->pending_lock);
  vn_renderer_shmem_cache_fini(&desktop->shmem_cache);
  desktop_gpu_context_destroy(desktop->context);
  desktop_gpu_close(desktop->gpu);
  vk_free(alloc, desktop);
}

VkResult vn_renderer_create_desktop(struct vn_instance *instance,
                                    const VkAllocationCallbacks *alloc,
                                    struct vn_renderer **renderer) {
  struct desktop_renderer *desktop =
      vk_zalloc(alloc, sizeof(*desktop), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
  if (!desktop)
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  desktop->instance = instance;
  simple_mtx_init(&desktop->pending_lock, mtx_plain);
  list_inithead(&desktop->pending);
  vn_renderer_shmem_cache_init(&desktop->shmem_cache, &desktop->base, desktop_shmem_destroy_now);
  desktop->gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_VENUS);
  if (!desktop->gpu || desktop_gpu_get_capabilities(desktop->gpu, &desktop->capabilities) ||
      desktop->capabilities.capset_size < sizeof(struct virgl_renderer_capset_venus)) {
    desktop_destroy(&desktop->base, alloc);
    return VK_ERROR_INITIALIZATION_FAILED;
  }

  desktop->context =
      desktop_gpu_context_create(desktop->gpu, "mesa-venus", desktop->capabilities.max_timelines);
  if (!desktop->context) {
    desktop_destroy(&desktop->base, alloc);
    return VK_ERROR_INITIALIZATION_FAILED;
  }

  desktop_init_renderer_info(desktop);

  desktop->base.ops.destroy = desktop_destroy;
  desktop->base.ops.submit = desktop_submit;
  desktop->base.ops.wait = desktop_wait;
  desktop->base.shmem_ops.create = desktop_shmem_create;
  desktop->base.shmem_ops.destroy = desktop_shmem_destroy;
  desktop->base.bo_ops.create_from_device_memory = desktop_bo_create_from_device_memory;
  desktop->base.bo_ops.create_from_dma_buf = NULL;
  desktop->base.bo_ops.destroy = desktop_bo_destroy;
  desktop->base.bo_ops.export_dma_buf = desktop_bo_export;
  desktop->base.bo_ops.export_sync_file = desktop_bo_export_sync_file;
  desktop->base.bo_ops.map = desktop_bo_map;
  desktop->base.bo_ops.flush = desktop_bo_flush;
  desktop->base.bo_ops.invalidate = desktop_bo_invalidate;
  desktop->base.sync_ops.create = desktop_sync_create;
  desktop->base.sync_ops.create_from_syncobj = NULL;
  desktop->base.sync_ops.destroy = desktop_sync_destroy;
  desktop->base.sync_ops.export_syncobj = NULL;
  desktop->base.sync_ops.reset = desktop_sync_reset;
  desktop->base.sync_ops.read = desktop_sync_read;
  desktop->base.sync_ops.write = desktop_sync_write;

  *renderer = &desktop->base;
  if (VN_DEBUG(INIT))
    vn_log(instance, "DesktopOS GPU service backend initialized");
  return VK_SUCCESS;
}
