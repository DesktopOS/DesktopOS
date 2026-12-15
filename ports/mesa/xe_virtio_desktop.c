/*
 * Copyright (C) Andrew Harper
 * SPDX-License-Identifier: MIT
 *
 * The xe native context for Mesa's Intel virtio layer: the DRM_IOCTL_XE_* calls ANV makes, sent
 * as <gpu/xe_native.h>'s commands over vdrm to the Intel GPU driver. Copied into
 * src/intel/dev/virtio by tools/mesa-port.py; see ports/mesa/README.md#anv and
 * drivers/gpu.md#the-intel-native-context. The SDK exports it for the Mesa Linux programs load in a
 * virtual machine, whose vdrm reaches the same driver through Linux's virtio-gpu node.
 *
 * Each function returns 0 or a positive errno, as the layer's i915 commands do.
 */

#include "intel_virtio_priv.h"

#include "drm-uapi/xe_drm.h"
#include <gpu/xe_native.h>

static_assert(sizeof(desktop_xe_request) == sizeof(struct vdrm_ccmd_req),
              "the xe native context frames commands as vdrm does");

#define XE_REQUEST(name, size) ((desktop_xe_request){.cmd = DESKTOP_XE_##name, .len = (size)})
#define VDRM_REQUEST(request) ((struct vdrm_ccmd_req *)&(request)->hdr)

/* What one query response may carry, well within the response memory. */
#define XE_QUERY_CHUNK 4096

/* The exec queue priority xe gives a queue that sets none: DRM_SCHED_PRIORITY_NORMAL. */
#define XE_DEFAULT_PRIORITY 1

/* vdrm's own failures, which the desktop transport gives as negative errnos. */
static int transport_error(int ret) { return ret < 0 ? -ret : EIO; }

bool xe_virtio_connect(struct intel_virtio_device *dev, int fd) {
  dev->vdrm = vdrm_device_connect(fd, DESKTOP_XE_CONTEXT_TYPE);
  if (!dev->vdrm)
    return false;

  /* The capset's member for this context type, whose major version must be this one's. */
  desktop_xe_capset capset;
  static_assert(sizeof(capset) <= sizeof(dev->vdrm->caps.u), "the capset fits its union");
  memcpy(&capset, &dev->vdrm->caps.u, sizeof(capset));
  if ((capset.version >> 16) != DESKTOP_XE_VERSION_MAJOR) {
    mesa_loge("the GPU speaks xe native context %u.%u, not %u.x", capset.version >> 16,
              capset.version & 0xffff, DESKTOP_XE_VERSION_MAJOR);
    vdrm_device_close(dev->vdrm);
    dev->vdrm = NULL;
    return false;
  }
  dev->is_xe = true;
  dev->xe_compressed_pat = capset.compressed_pat;
#ifdef __managarm__
  dev->sync = vdrm_desktop_get_sync(dev->vdrm);
#endif
  return true;
}

bool intel_virtio_is_xe(int fd) {
  struct intel_virtio_device *dev = fd_to_intel_virtio_device(fd);
  return dev && dev->is_xe;
}

/* The PAT index compressed memory takes, which replaces Mesa's own compressed entries, or 0 where
 * nothing may be compressed. */
uint32_t intel_virtio_xe_compressed_pat(int fd) {
  struct intel_virtio_device *dev = fd_to_intel_virtio_device(fd);
  return dev && dev->is_xe ? dev->xe_compressed_pat : 0;
}

#ifdef __managarm__
/* Undoes intel_virtio_bo_mmap, which mapped the whole buffer through libgpu, in place of munmap. */
int intel_virtio_bo_unmap(int fd, uint32_t handle) {
  struct intel_virtio_device *dev = fd_to_intel_virtio_device(fd);
  return dev ? vdrm_bo_unmap(dev->vdrm, handle) : -EINVAL;
}

/* An imported buffer's size, which lseek(SEEK_END) gives on a Linux dma-buf, or -1. */
int64_t intel_virtio_bo_size(int fd, uint32_t handle) {
  struct intel_virtio_device *dev = fd_to_intel_virtio_device(fd);
  return dev ? vdrm_bo_size(dev->vdrm, handle) : -1;
}
#endif

static uint32_t queue_timeline(struct intel_virtio_device *dev, uint32_t exec_queue_id) {
  if (exec_queue_id >= dev->xe_timeline_count)
    return 0;
  return dev->xe_timelines[exec_queue_id];
}

static int remember_queue(struct intel_virtio_device *dev, uint32_t exec_queue_id,
                          uint32_t timeline) {
  if (exec_queue_id >= dev->xe_timeline_count) {
    uint32_t count = MAX2(exec_queue_id + 1, dev->xe_timeline_count * 2);
    uint32_t *timelines = realloc(dev->xe_timelines, count * sizeof(*timelines));
    if (!timelines)
      return ENOMEM;
    memset(timelines + dev->xe_timeline_count, 0,
           (count - dev->xe_timeline_count) * sizeof(*timelines));
    dev->xe_timelines = timelines;
    dev->xe_timeline_count = count;
  }
  dev->xe_timelines[exec_queue_id] = timeline;
  return 0;
}

/* Splits drm_xe_syncs into the syncobjs a submission waits on and those it signals. User fences
 * are not part of the protocol, and ANV makes none.
 */
static int split_syncs(const struct drm_xe_sync *syncs, uint32_t count,
                       struct vdrm_execbuf_params *p) {
  uint32_t waits = 0, signals = 0;

  for (uint32_t i = 0; i < count; i++) {
    if (syncs[i].extensions || (syncs[i].type != DRM_XE_SYNC_TYPE_SYNCOBJ &&
                                syncs[i].type != DRM_XE_SYNC_TYPE_TIMELINE_SYNCOBJ))
      return EINVAL;
    if (syncs[i].flags & DRM_XE_SYNC_FLAG_SIGNAL)
      signals++;
    else
      waits++;
  }

  p->in_syncobjs = waits ? calloc(waits, sizeof(*p->in_syncobjs)) : NULL;
  p->out_syncobjs = signals ? calloc(signals, sizeof(*p->out_syncobjs)) : NULL;
  if ((waits && !p->in_syncobjs) || (signals && !p->out_syncobjs))
    return ENOMEM;

  for (uint32_t i = 0; i < count; i++) {
    uint64_t point =
        syncs[i].type == DRM_XE_SYNC_TYPE_TIMELINE_SYNCOBJ ? syncs[i].timeline_value : 0;
    struct drm_virtgpu_execbuffer_syncobj *s = (syncs[i].flags & DRM_XE_SYNC_FLAG_SIGNAL)
                                                   ? &p->out_syncobjs[p->num_out_syncobjs++]
                                                   : &p->in_syncobjs[p->num_in_syncobjs++];
    s->handle = syncs[i].handle;
    s->point = point;
  }
  return 0;
}

static void free_syncs(struct vdrm_execbuf_params *p) {
  free(p->in_syncobjs);
  free(p->out_syncobjs);
}

/* What a query sends with it: ENGINE_CYCLES' engine and clock, UC_FW_VERSION's type. */
static uint32_t query_input_size(uint32_t query) {
  switch (query) {
  case DRM_XE_DEVICE_QUERY_ENGINE_CYCLES:
    return sizeof(struct drm_xe_query_engine_cycles);
  case DRM_XE_DEVICE_QUERY_UC_FW_VERSION:
    return sizeof(struct drm_xe_query_uc_fw_version);
  default:
    return 0;
  }
}

static int xe_device_query(struct intel_virtio_device *dev, struct drm_xe_device_query *query) {
  if (query->extensions)
    return EINVAL;

  uint32_t in_size = query_input_size(query->query);
  if (in_size && query->size && query->size < in_size)
    return EINVAL;
  uint32_t request_size = align(sizeof(desktop_xe_device_query) + in_size, 8);
  uint8_t *data = (uint8_t *)(uintptr_t)query->data;
  uint32_t offset = 0;

  for (;;) {
    uint32_t chunk = query->size ? MIN2(query->size - offset, XE_QUERY_CHUNK) : 0;
    desktop_xe_device_query *req = calloc(1, request_size);
    if (!req)
      return ENOMEM;
    req->hdr = XE_REQUEST(DEVICE_QUERY, request_size);
    req->query = query->query;
    req->size = chunk;
    req->offset = offset;
    req->in_size = in_size;
    if (in_size && query->size)
      memcpy(req->in, data, in_size);

    desktop_xe_device_query_response *rsp =
        vdrm_alloc_rsp(dev->vdrm, VDRM_REQUEST(req), sizeof(*rsp) + chunk);
    int ret = vdrm_send_req(dev->vdrm, VDRM_REQUEST(req), true);
    free(req);
    if (ret)
      return transport_error(ret);
    if (rsp->ret)
      return -rsp->ret;
    if (rsp->len > chunk)
      return EIO;

    if (!query->size) {
      query->size = rsp->total_size;
      return 0;
    }
    memcpy(data + offset, rsp->payload, rsp->len);
    offset += rsp->len;
    if (!rsp->len || offset >= MIN2(query->size, rsp->total_size)) {
      query->size = MIN2(query->size, rsp->total_size);
      return 0;
    }
  }
}

static int xe_gem_create(struct intel_virtio_device *dev, struct drm_xe_gem_create *create) {
  /* Protected content is not offered. */
  if (create->extensions)
    return EINVAL;

  desktop_xe_gem_create req = {
      .hdr = XE_REQUEST(GEM_CREATE, sizeof(req)),
      .size = create->size,
      .placement = create->placement,
      .flags = create->flags,
      .vm_id = create->vm_id,
      .blob_id = p_atomic_inc_return(&dev->next_blob_id),
      .cpu_caching = create->cpu_caching,
  };
  desktop_xe_gem_create_response *rsp = vdrm_alloc_rsp(dev->vdrm, VDRM_REQUEST(&req), sizeof(*rsp));

  /* A buffer private to a VM is never shared. */
  uint32_t blob_flags = VIRTGPU_BLOB_FLAG_USE_MAPPABLE;
  if (!create->vm_id)
    blob_flags |= VIRTGPU_BLOB_FLAG_USE_SHAREABLE;

  uint32_t handle = vdrm_bo_create(dev->vdrm, create->size, blob_flags, req.blob_id,
                                   DRM_VIRTGPU_BLOB_FLAG_HINT_DEFER_MAPPING, VDRM_REQUEST(&req));
  if (!handle)
    return rsp->ret ? -rsp->ret : ENOMEM;
  if (rsp->ret) {
    vdrm_bo_close(dev->vdrm, handle);
    return -rsp->ret;
  }
  create->handle = handle;
  return 0;
}

static int xe_vm_create(struct intel_virtio_device *dev, struct drm_xe_vm_create *create) {
  if (create->extensions)
    return EINVAL;

  desktop_xe_vm_create req = {
      .hdr = XE_REQUEST(VM_CREATE, sizeof(req)),
      .flags = create->flags,
  };
  desktop_xe_vm_create_response *rsp = vdrm_alloc_rsp(dev->vdrm, VDRM_REQUEST(&req), sizeof(*rsp));
  int ret = vdrm_send_req(dev->vdrm, VDRM_REQUEST(&req), true);
  if (ret)
    return transport_error(ret);
  if (rsp->ret)
    return -rsp->ret;
  create->vm_id = rsp->vm_id;
  return 0;
}

static int xe_vm_destroy(struct intel_virtio_device *dev, struct drm_xe_vm_destroy *destroy) {
  desktop_xe_vm_destroy req = {
      .hdr = XE_REQUEST(VM_DESTROY, sizeof(req)),
      .vm_id = destroy->vm_id,
  };
  desktop_xe_result *rsp = vdrm_alloc_rsp(dev->vdrm, VDRM_REQUEST(&req), sizeof(*rsp));
  int ret = vdrm_send_req(dev->vdrm, VDRM_REQUEST(&req), true);
  return ret ? transport_error(ret) : -rsp->ret;
}

/* Binds go through vdrm_execbuf, on the bind queue's timeline or timeline 0, so their waits and
 * signals ride the submission as an exec's do; the response is read once the driver ran it.
 */
static int xe_vm_bind(struct intel_virtio_device *dev, struct drm_xe_vm_bind *bind) {
  if (bind->extensions)
    return EINVAL;

  const struct drm_xe_vm_bind_op *ops =
      bind->num_binds > 1 ? (const struct drm_xe_vm_bind_op *)(uintptr_t)bind->vector_of_binds
                          : &bind->bind;
  uint32_t size = sizeof(desktop_xe_vm_bind) + bind->num_binds * sizeof(desktop_xe_bind_op);
  desktop_xe_vm_bind *req = calloc(1, size);
  if (!req)
    return ENOMEM;
  req->hdr = XE_REQUEST(VM_BIND, size);
  req->vm_id = bind->vm_id;
  req->exec_queue_id = bind->exec_queue_id;
  req->num_binds = bind->num_binds;
  for (uint32_t i = 0; i < bind->num_binds; i++) {
    if (ops[i].extensions || ops[i].op == DRM_XE_VM_BIND_OP_MAP_USERPTR ||
        ops[i].op == DRM_XE_VM_BIND_OP_PREFETCH) {
      free(req);
      return EINVAL;
    }
    req->ops[i] = (desktop_xe_bind_op){
        .res_id = ops[i].obj ? vdrm_handle_to_res_id(dev->vdrm, ops[i].obj) : 0,
        .pat_index = ops[i].pat_index,
        .obj_offset = ops[i].obj_offset,
        .range = ops[i].range,
        .addr = ops[i].addr,
        .op = ops[i].op,
        .flags = ops[i].flags,
    };
  }

  desktop_xe_result *rsp = vdrm_alloc_rsp(dev->vdrm, VDRM_REQUEST(req), sizeof(*rsp));
  struct vdrm_execbuf_params p = {
      .req = VDRM_REQUEST(req),
      .ring_idx = bind->exec_queue_id ? queue_timeline(dev, bind->exec_queue_id) : 0,
  };
  int ret = split_syncs((const struct drm_xe_sync *)(uintptr_t)bind->syncs, bind->num_syncs, &p);
  if (!ret) {
    ret = vdrm_execbuf(dev->vdrm, &p);
    ret = ret ? transport_error(ret) : 0;
  }
  if (!ret) {
    vdrm_host_sync(dev->vdrm, VDRM_REQUEST(req));
    ret = -rsp->ret;
  }
  free_syncs(&p);
  free(req);
  return ret;
}

/* The properties ANV sets on a queue: its priority, and protected content, which is refused. */
static int queue_properties(uint64_t extension, uint32_t *priority) {
  while (extension) {
    const struct drm_xe_ext_set_property *property =
        (const struct drm_xe_ext_set_property *)(uintptr_t)extension;
    if (property->base.name != DRM_XE_EXEC_QUEUE_EXTENSION_SET_PROPERTY)
      return EINVAL;
    switch (property->property) {
    case DRM_XE_EXEC_QUEUE_SET_PROPERTY_PRIORITY:
      *priority = property->value;
      break;
    default:
      return EINVAL;
    }
    extension = property->base.next_extension;
  }
  return 0;
}

static int xe_exec_queue_create(struct intel_virtio_device *dev,
                                struct drm_xe_exec_queue_create *create) {
  uint32_t priority = XE_DEFAULT_PRIORITY;
  int ret = queue_properties(create->extensions, &priority);
  if (ret)
    return ret;

  uint32_t placements = create->width * create->num_placements;
  uint32_t size = sizeof(desktop_xe_exec_queue_create) + placements * sizeof(desktop_xe_engine);
  desktop_xe_exec_queue_create *req = calloc(1, size);
  if (!req)
    return ENOMEM;
  req->hdr = XE_REQUEST(EXEC_QUEUE_CREATE, size);
  req->vm_id = create->vm_id;
  req->flags = create->flags;
  req->width = create->width;
  req->num_placements = create->num_placements;
  req->priority = priority;
  const struct drm_xe_engine_class_instance *instances =
      (const struct drm_xe_engine_class_instance *)(uintptr_t)create->instances;
  for (uint32_t i = 0; i < placements; i++) {
    req->instances[i] = (desktop_xe_engine){
        .engine_class = instances[i].engine_class,
        .engine_instance = instances[i].engine_instance,
        .gt_id = instances[i].gt_id,
    };
  }

  desktop_xe_exec_queue_create_response *rsp =
      vdrm_alloc_rsp(dev->vdrm, VDRM_REQUEST(req), sizeof(*rsp));
  ret = vdrm_send_req(dev->vdrm, VDRM_REQUEST(req), true);
  free(req);
  if (ret)
    return transport_error(ret);
  if (rsp->ret)
    return -rsp->ret;
  ret = remember_queue(dev, rsp->exec_queue_id, rsp->timeline);
  if (ret)
    return ret;
  create->exec_queue_id = rsp->exec_queue_id;
  return 0;
}

static int xe_exec_queue_destroy(struct intel_virtio_device *dev,
                                 struct drm_xe_exec_queue_destroy *destroy) {
  desktop_xe_exec_queue_destroy req = {
      .hdr = XE_REQUEST(EXEC_QUEUE_DESTROY, sizeof(req)),
      .exec_queue_id = destroy->exec_queue_id,
  };
  desktop_xe_result *rsp = vdrm_alloc_rsp(dev->vdrm, VDRM_REQUEST(&req), sizeof(*rsp));
  int ret = vdrm_send_req(dev->vdrm, VDRM_REQUEST(&req), true);
  if (ret)
    return transport_error(ret);
  if (!rsp->ret)
    remember_queue(dev, destroy->exec_queue_id, 0);
  return -rsp->ret;
}

static int xe_exec_queue_get_property(struct intel_virtio_device *dev,
                                      struct drm_xe_exec_queue_get_property *property) {
  desktop_xe_exec_queue_get_property req = {
      .hdr = XE_REQUEST(EXEC_QUEUE_GET_PROPERTY, sizeof(req)),
      .exec_queue_id = property->exec_queue_id,
      .property = property->property,
  };
  desktop_xe_exec_queue_get_property_response *rsp =
      vdrm_alloc_rsp(dev->vdrm, VDRM_REQUEST(&req), sizeof(*rsp));
  int ret = vdrm_send_req(dev->vdrm, VDRM_REQUEST(&req), true);
  if (ret)
    return transport_error(ret);
  if (rsp->ret)
    return -rsp->ret;
  property->value = rsp->value;
  return 0;
}

/* An exec is not answered: one the driver refuses bans its queue, which ANV reads back. */
static int xe_exec(struct intel_virtio_device *dev, struct drm_xe_exec *exec) {
  if (exec->extensions || exec->num_batch_buffer > 1)
    return EINVAL;

  desktop_xe_exec req = {
      .hdr = XE_REQUEST(EXEC, sizeof(req)),
      .exec_queue_id = exec->exec_queue_id,
      .num_batch_buffer = exec->num_batch_buffer,
      .address = exec->address,
  };
  struct vdrm_execbuf_params p = {
      .req = VDRM_REQUEST(&req),
      .ring_idx = queue_timeline(dev, exec->exec_queue_id),
  };
  if (!p.ring_idx)
    return ENOENT;
  int ret = split_syncs((const struct drm_xe_sync *)(uintptr_t)exec->syncs, exec->num_syncs, &p);
  if (!ret) {
    ret = vdrm_execbuf(dev->vdrm, &p);
    ret = ret ? transport_error(ret) : 0;
  }
  free_syncs(&p);
  return ret;
}

int xe_virtio_ioctl(struct intel_virtio_device *dev, unsigned long cmd, void *arg) {
  switch (cmd) {
  case DRM_IOCTL_XE_DEVICE_QUERY:
    return xe_device_query(dev, arg);
  case DRM_IOCTL_XE_GEM_CREATE:
    return xe_gem_create(dev, arg);
  case DRM_IOCTL_XE_VM_CREATE:
    return xe_vm_create(dev, arg);
  case DRM_IOCTL_XE_VM_DESTROY:
    return xe_vm_destroy(dev, arg);
  case DRM_IOCTL_XE_VM_BIND:
    return xe_vm_bind(dev, arg);
  case DRM_IOCTL_XE_EXEC_QUEUE_CREATE:
    return xe_exec_queue_create(dev, arg);
  case DRM_IOCTL_XE_EXEC_QUEUE_DESTROY:
    return xe_exec_queue_destroy(dev, arg);
  case DRM_IOCTL_XE_EXEC_QUEUE_GET_PROPERTY:
    return xe_exec_queue_get_property(dev, arg);
  case DRM_IOCTL_XE_EXEC:
    return xe_exec(dev, arg);
  case DRM_IOCTL_XE_GEM_MMAP_OFFSET:
    /* Mapping goes through vdrm (intel_virtio_bo_mmap), which needs no offset. */
    ((struct drm_xe_gem_mmap_offset *)arg)->offset = 0;
    return 0;
  default:
    /* VM_GET_PROPERTY (no fault reports), WAIT_USER_FENCE, MADVISE and observation. */
    return ENOTTY;
  }
}
