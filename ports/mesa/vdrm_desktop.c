/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* vdrm over libgpu: Mesa's native-context transport, with a GPU service's context in place of a
 * virtio-gpu device node, and DRM syncobjs kept in the process. */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vdrm.h"

#include "drm-uapi/drm.h"
#include "drm-uapi/virtgpu_drm.h"
#include "util/hash_table.h"
#include "util/log.h"
#include "util/os_time.h"
#include "util/u_math.h"
#include "util/u_sync_provider.h"

#include <gpu/native.h>
#include <gpu/progress.h>
#include <gpu/xe_native.h>

/* The response memory, blob ID 0, as vdrm's virtgpu backend sizes it. */
#define DESKTOP_SHMEM_SIZE 0x4000

/* The context type Mesa's Asahi virtio layer connects with, which no header of Mesa's names. */
#define DESKTOP_ASAHI_CONTEXT_TYPE 4

/* The longest a wait blocks on GPU progress before rechecking. A syncobj can also be signaled by
 * the CPU, which changes nothing the driver's progress page reports, so a wait for such a value
 * finds it at the next recheck. */
#define DESKTOP_WAIT_SLICE_NS 2000000ull

/* A submission's completion on one timeline of the context. */
struct desktop_token {
  uint32_t timeline;
  uint64_t completion;
};

/* A sync file this context did not make, such as another process's or one Chromium merged, waited
 * for by its readiness: it is signaled once readable. Shared by every fence waiting for it, and
 * closed with the last. Guarded by sync_lock. */
struct desktop_external {
  uint32_t references;
  int descriptor;
};

/* What a syncobj point waits for: the submissions still running, and the sync files from elsewhere
 * not yet readable. Empty once signaled. */
struct desktop_fence {
  uint32_t count;
  struct desktop_token *tokens;
  uint32_t external_count;
  struct desktop_external **externals;
};

struct desktop_point {
  uint64_t point;
  struct desktop_fence fence;
};

/* A DRM syncobj, as a chain of points in ascending order, as the kernel's dma_fence_chain keeps a
 * timeline. A binary syncobj is one point, 0. With no points it has no fence: nothing has been
 * submitted to signal it. Signaled points at the front are dropped, but for the last, once their
 * value is in `signaled`. */
struct desktop_syncobj {
  uint64_t signaled;
  uint32_t count;
  struct desktop_point *points;
};

struct desktop_device {
  struct vdrm_device base;
  desktop_gpu *gpu;
  desktop_gpu_context *context;
  desktop_gpu_capabilities capabilities;
  desktop_gpu_resource *shmem;

  /* Blobs by vdrm handle, the next handle, and the blobs mapped. Guarded by handles_lock. */
  simple_mtx_t handles_lock;
  struct hash_table_u64 *handles;
  uint32_t next_handle;
  struct hash_table_u64 *mappings;

  /* Syncobjs by handle, the next handle, and the last completion submitted on each timeline.
   * Guarded by sync_lock. */
  simple_mtx_t sync_lock;
  struct hash_table_u64 *syncobjs;
  uint32_t next_syncobj;
  uint64_t last[DESKTOP_GPU_MAX_TIMELINES];
};
DEFINE_CAST(vdrm_device, desktop_device)

/* A blob's one mapping, which libgpu makes once a resource, shared by every vdrm_bo_map of it until
 * as many vdrm_bo_unmaps: ANV maps a buffer again for each suballocation of it it maps. */
struct desktop_mapping {
  void *address;
  size_t size;
  uint32_t count;
};

struct desktop_sync_provider {
  struct util_sync_provider base;
  struct desktop_device *device;
};

static struct desktop_device *provider_device(struct util_sync_provider *p) {
  return ((struct desktop_sync_provider *)p)->device;
}

static int fail(int error) {
  errno = error;
  return -error;
}

/* Whether a submission has completed. One on a lost context never will, and counts as complete so
 * that nothing waits for it forever; the loss is reported by the context's own queries. */
static bool token_done(struct desktop_device *device, const struct desktop_token *token) {
  return desktop_gpu_completed(device->context, token->timeline, token->completion) != 0;
}

/* Whether a sync file has been signaled, without waiting. One that cannot be watched counts as
 * signaled, so that nothing waits for it forever. */
static bool external_done(const struct desktop_external *external) {
  struct pollfd watch = {.fd = external->descriptor, .events = POLLIN};
  int ready = poll(&watch, 1, 0);
  return ready != 0;
}

static void external_release(struct desktop_external *external) {
  if (--external->references)
    return;
  close(external->descriptor);
  free(external);
}

static bool fence_empty(const struct desktop_fence *fence) {
  return !fence->count && !fence->external_count;
}

static void fence_free(struct desktop_fence *fence) {
  for (uint32_t i = 0; i < fence->external_count; i++)
    external_release(fence->externals[i]);
  free(fence->externals);
  free(fence->tokens);
  *fence = (struct desktop_fence){0};
}

static void fence_prune(struct desktop_device *device, struct desktop_fence *fence) {
  uint32_t kept = 0;
  for (uint32_t i = 0; i < fence->count; i++) {
    if (!token_done(device, &fence->tokens[i]))
      fence->tokens[kept++] = fence->tokens[i];
  }
  fence->count = kept;

  kept = 0;
  for (uint32_t i = 0; i < fence->external_count; i++) {
    if (external_done(fence->externals[i]))
      external_release(fence->externals[i]);
    else
      fence->externals[kept++] = fence->externals[i];
  }
  fence->external_count = kept;
}

static bool fence_append(struct desktop_fence *fence, const struct desktop_token *tokens,
                         uint32_t count) {
  if (!count)
    return true;
  struct desktop_token *grown =
      realloc(fence->tokens, (fence->count + count) * sizeof(*fence->tokens));
  if (!grown)
    return false;
  memcpy(grown + fence->count, tokens, count * sizeof(*tokens));
  fence->tokens = grown;
  fence->count += count;
  return true;
}

/* Adds another fence's sync files from elsewhere, sharing them. */
static bool fence_append_externals(struct desktop_fence *fence, struct desktop_external **externals,
                                   uint32_t count) {
  if (!count)
    return true;
  struct desktop_external **grown =
      realloc(fence->externals, (fence->external_count + count) * sizeof(*fence->externals));
  if (!grown)
    return false;
  for (uint32_t i = 0; i < count; i++) {
    externals[i]->references++;
    grown[fence->external_count + i] = externals[i];
  }
  fence->externals = grown;
  fence->external_count += count;
  return true;
}

static void syncobj_clear(struct desktop_syncobj *syncobj) {
  for (uint32_t i = 0; i < syncobj->count; i++)
    fence_free(&syncobj->points[i].fence);
  free(syncobj->points);
  syncobj->points = NULL;
  syncobj->count = 0;
  syncobj->signaled = 0;
}

/* Drops completed submissions, then the signaled points at the front but the last. */
static void syncobj_prune(struct desktop_device *device, struct desktop_syncobj *syncobj) {
  for (uint32_t i = 0; i < syncobj->count; i++)
    fence_prune(device, &syncobj->points[i].fence);
  uint32_t dropped = 0;
  while (dropped + 1 < syncobj->count && fence_empty(&syncobj->points[dropped].fence)) {
    syncobj->signaled = MAX2(syncobj->signaled, syncobj->points[dropped].point);
    fence_free(&syncobj->points[dropped].fence);
    dropped++;
  }
  if (dropped) {
    memmove(syncobj->points, syncobj->points + dropped,
            (syncobj->count - dropped) * sizeof(*syncobj->points));
    syncobj->count -= dropped;
  }
}

/* What waiting for `point` waits for: the chain up to the first point at or past it, or the whole
 * chain for point 0. False if nothing submitted reaches it. `fence` is left empty if it has
 * signaled. */
static bool syncobj_fence(const struct desktop_syncobj *syncobj, uint64_t point,
                          struct desktop_fence *fence) {
  *fence = (struct desktop_fence){0};
  if (point && point <= syncobj->signaled)
    return true;
  if (!syncobj->count)
    return false;

  uint32_t last = syncobj->count - 1;
  if (point) {
    for (last = 0; last < syncobj->count && syncobj->points[last].point < point; last++)
      ;
    if (last == syncobj->count)
      return false;
  }
  for (uint32_t i = 0; i <= last; i++) {
    const struct desktop_fence *from = &syncobj->points[i].fence;
    if (!fence_append(fence, from->tokens, from->count) ||
        !fence_append_externals(fence, from->externals, from->external_count)) {
      fence_free(fence);
      return false;
    }
  }
  return true;
}

/* Replaces the syncobj's fence, as a binary signal does; takes the fence's tokens. */
static void syncobj_replace(struct desktop_syncobj *syncobj, struct desktop_fence fence) {
  struct desktop_point *point = malloc(sizeof(*point));
  syncobj_clear(syncobj);
  if (!point) {
    /* The fence is then waited for no longer than it has already run. */
    fence_free(&fence);
    return;
  }
  point->point = 0;
  point->fence = fence;
  syncobj->points = point;
  syncobj->count = 1;
}

/* Adds a timeline point; takes the fence's tokens. */
static int syncobj_add(struct desktop_syncobj *syncobj, uint64_t value,
                       struct desktop_fence fence) {
  struct desktop_point *grown =
      realloc(syncobj->points, (syncobj->count + 1) * sizeof(*syncobj->points));
  if (!grown) {
    fence_free(&fence);
    return -ENOMEM;
  }
  syncobj->points = grown;
  uint32_t at = syncobj->count;
  while (at && grown[at - 1].point > value)
    at--;
  memmove(grown + at + 1, grown + at, (syncobj->count - at) * sizeof(*grown));
  grown[at].point = value;
  grown[at].fence = fence;
  syncobj->count++;
  return 0;
}

static int syncobj_set(struct desktop_syncobj *syncobj, uint64_t point,
                       struct desktop_fence fence) {
  if (!point) {
    syncobj_replace(syncobj, fence);
    return 0;
  }
  return syncobj_add(syncobj, point, fence);
}

static struct desktop_syncobj *syncobj_find(struct desktop_device *device, uint32_t handle) {
  return _mesa_hash_table_u64_search(device->syncobjs, handle);
}

static int sync_create(struct util_sync_provider *p, uint32_t flags, uint32_t *handle) {
  struct desktop_device *device = provider_device(p);
  struct desktop_syncobj *syncobj = calloc(1, sizeof(*syncobj));
  if (!syncobj)
    return fail(ENOMEM);
  if (flags & DRM_SYNCOBJ_CREATE_SIGNALED)
    syncobj_replace(syncobj, (struct desktop_fence){0});

  simple_mtx_lock(&device->sync_lock);
  *handle = ++device->next_syncobj;
  _mesa_hash_table_u64_insert(device->syncobjs, *handle, syncobj);
  simple_mtx_unlock(&device->sync_lock);
  return 0;
}

static int sync_destroy(struct util_sync_provider *p, uint32_t handle) {
  struct desktop_device *device = provider_device(p);
  simple_mtx_lock(&device->sync_lock);
  struct desktop_syncobj *syncobj = syncobj_find(device, handle);
  if (syncobj)
    _mesa_hash_table_u64_remove(device->syncobjs, handle);
  simple_mtx_unlock(&device->sync_lock);
  if (!syncobj)
    return fail(EINVAL);
  syncobj_clear(syncobj);
  free(syncobj);
  return 0;
}

/* A syncobj itself lives in this process, so it has no file descriptor of its own, which
 * VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD would share. What it waits for does: a sync file. */
static int sync_handle_to_fd(struct util_sync_provider *p, uint32_t handle, int *fd) {
  return fail(ENOTSUP);
}

static int sync_fd_to_handle(struct util_sync_provider *p, int fd, uint32_t *handle) {
  return fail(ENOTSUP);
}

/* Replaces the syncobj's fence with what a sync file waits for, as a binary signal does. One that
 * libgpu made for this context becomes its submissions, which work on their own timeline needs no
 * wait for; any other is waited for by its readiness, on a duplicate the fence keeps. -1 is a
 * signaled one, as Vulkan has it. */
static int sync_import_sync_file(struct util_sync_provider *p, uint32_t handle, int fd) {
  struct desktop_device *device = provider_device(p);
  struct desktop_fence fence = {0};
  if (fd >= 0) {
    uint32_t timelines[4];
    uint64_t completions[4];
    int count = desktop_gpu_sync_file_submissions(device->context, fd, timelines, completions,
                                                  ARRAY_SIZE(timelines));
    uint32_t *more_timelines = NULL;
    uint64_t *more_completions = NULL;
    if (count > (int)ARRAY_SIZE(timelines)) {
      more_timelines = malloc(count * sizeof(*more_timelines));
      more_completions = malloc(count * sizeof(*more_completions));
      int again = (more_timelines && more_completions)
                      ? desktop_gpu_sync_file_submissions(device->context, fd, more_timelines,
                                                          more_completions, count)
                      : -1;
      /* Signaled meanwhile; it cannot gain submissions. */
      count = MIN2(again, count);
    }
    const uint32_t *from_timelines = more_timelines ? more_timelines : timelines;
    const uint64_t *from_completions = more_completions ? more_completions : completions;
    for (int i = 0; i < count; i++) {
      struct desktop_token token = {from_timelines[i], from_completions[i]};
      if (!fence_append(&fence, &token, 1)) {
        count = -1;
        break;
      }
    }
    free(more_timelines);
    free(more_completions);

    if (count < 0) {
      fence_free(&fence);
      struct desktop_external *external = calloc(1, sizeof(*external));
      if (!external)
        return fail(ENOMEM);
      external->descriptor = fcntl(fd, F_DUPFD_CLOEXEC, 0);
      if (external->descriptor < 0) {
        const int error = errno;
        free(external);
        return fail(error == EBADF ? EINVAL : error);
      }
      /* The fence takes the only reference. */
      if (!fence_append_externals(&fence, &external, 1)) {
        close(external->descriptor);
        free(external);
        return fail(ENOMEM);
      }
    }
  }

  simple_mtx_lock(&device->sync_lock);
  struct desktop_syncobj *syncobj = syncobj_find(device, handle);
  if (syncobj)
    syncobj_replace(syncobj, fence);
  simple_mtx_unlock(&device->sync_lock);
  if (!syncobj) {
    simple_mtx_lock(&device->sync_lock);
    fence_free(&fence);
    simple_mtx_unlock(&device->sync_lock);
    return fail(EINVAL);
  }
  return 0;
}

/* Waits on the processor until every sync file from elsewhere in `fence` is readable. */
static void fence_wait_externals(const struct desktop_fence *fence) {
  for (uint32_t i = 0; i < fence->external_count; i++) {
    struct pollfd watch = {.fd = fence->externals[i]->descriptor, .events = POLLIN};
    while (poll(&watch, 1, -1) < 0 && errno == EINTR)
      ;
  }
}

/* A sync file for what the syncobj's fence waits for, as DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD with
 * EXPORT_SYNC_FILE gives: libgpu's, for its submissions, which becomes readable as they complete.
 * Sync files from elsewhere that it also waits for are waited for here first, unless one is all it
 * waits for, which is given back duplicated. EINVAL if nothing has been submitted to signal it. */
static int sync_export_sync_file(struct util_sync_provider *p, uint32_t handle, int *fd) {
  struct desktop_device *device = provider_device(p);
  struct desktop_fence fence;
  int error = 0;
  simple_mtx_lock(&device->sync_lock);
  struct desktop_syncobj *syncobj = syncobj_find(device, handle);
  if (!syncobj) {
    error = EINVAL;
  } else {
    syncobj_prune(device, syncobj);
    if (!syncobj_fence(syncobj, 0, &fence))
      error = EINVAL;
  }
  simple_mtx_unlock(&device->sync_lock);
  if (error)
    return fail(error);

  if (!fence.count && fence.external_count == 1) {
    *fd = fcntl(fence.externals[0]->descriptor, F_DUPFD_CLOEXEC, 0);
    error = *fd < 0 ? ENOMEM : 0;
  } else {
    fence_wait_externals(&fence);
    uint32_t *timelines = malloc(MAX2(fence.count, 1) * sizeof(*timelines));
    uint64_t *completions = malloc(MAX2(fence.count, 1) * sizeof(*completions));
    if (!timelines || !completions) {
      error = ENOMEM;
    } else {
      for (uint32_t i = 0; i < fence.count; i++) {
        timelines[i] = fence.tokens[i].timeline;
        completions[i] = fence.tokens[i].completion;
      }
      if (desktop_gpu_sync_file_export(device->context, timelines, completions, fence.count, fd))
        error = ENOMEM;
    }
    free(timelines);
    free(completions);
  }

  simple_mtx_lock(&device->sync_lock);
  fence_free(&fence);
  simple_mtx_unlock(&device->sync_lock);
  return error ? fail(error) : 0;
}

/* Waits as DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT does, for points of `handles` (0 for each if `points`
 * is null) until the absolute CLOCK_MONOTONIC time `timeout`. */
static int sync_wait_points(struct desktop_device *device, const uint32_t *handles,
                            const uint64_t *points, unsigned count, int64_t timeout, unsigned flags,
                            uint32_t *first) {
  const bool all = flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL;
  for (;;) {
    /* Read before checking, so a completion after the check changes it and ends the wait. */
    const uint32_t generation = desktop_gpu_progress_generation(device->context);

    bool done = all;
    int error = 0;
    simple_mtx_lock(&device->sync_lock);
    for (unsigned i = 0; i < count; i++) {
      struct desktop_syncobj *syncobj = syncobj_find(device, handles[i]);
      if (!syncobj) {
        error = EINVAL;
        break;
      }
      syncobj_prune(device, syncobj);
      struct desktop_fence fence;
      const bool submitted = syncobj_fence(syncobj, points ? points[i] : 0, &fence);
      const bool signaled =
          submitted && (fence_empty(&fence) || (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE));
      fence_free(&fence);
      if (!submitted && !(flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT)) {
        error = EINVAL;
        break;
      }
      if (all && !signaled) {
        done = false;
        break;
      }
      if (!all && signaled) {
        if (first)
          *first = i;
        done = true;
        break;
      }
    }
    simple_mtx_unlock(&device->sync_lock);
    if (error)
      return fail(error);
    if (done)
      return 0;

    const int64_t now = os_time_get_nano();
    if (now >= timeout)
      return fail(ETIME);
    desktop_gpu_wait_progress(device->context, generation,
                              MIN2(DESKTOP_WAIT_SLICE_NS, (uint64_t)(timeout - now)));
  }
}

static int sync_wait(struct util_sync_provider *p, uint32_t *handles, unsigned count,
                     int64_t timeout, unsigned flags, uint32_t *first) {
  return sync_wait_points(provider_device(p), handles, NULL, count, timeout, flags, first);
}

static int sync_timeline_wait(struct util_sync_provider *p, uint32_t *handles, uint64_t *points,
                              unsigned count, int64_t timeout, unsigned flags, uint32_t *first) {
  return sync_wait_points(provider_device(p), handles, points, count, timeout, flags, first);
}

static int sync_reset(struct util_sync_provider *p, const uint32_t *handles, uint32_t count) {
  struct desktop_device *device = provider_device(p);
  int error = 0;
  simple_mtx_lock(&device->sync_lock);
  for (uint32_t i = 0; i < count; i++) {
    struct desktop_syncobj *syncobj = syncobj_find(device, handles[i]);
    if (syncobj)
      syncobj_clear(syncobj);
    else
      error = EINVAL;
  }
  simple_mtx_unlock(&device->sync_lock);
  return error ? fail(error) : 0;
}

static int sync_timeline_signal(struct util_sync_provider *p, const uint32_t *handles,
                                uint64_t *points, uint32_t count) {
  struct desktop_device *device = provider_device(p);
  int error = 0;
  simple_mtx_lock(&device->sync_lock);
  for (uint32_t i = 0; i < count && !error; i++) {
    struct desktop_syncobj *syncobj = syncobj_find(device, handles[i]);
    if (!syncobj)
      error = EINVAL;
    else if (syncobj_set(syncobj, points ? points[i] : 0, (struct desktop_fence){0}))
      error = ENOMEM;
  }
  simple_mtx_unlock(&device->sync_lock);
  return error ? fail(error) : 0;
}

static int sync_signal(struct util_sync_provider *p, const uint32_t *handles, uint32_t count) {
  return sync_timeline_signal(p, handles, NULL, count);
}

/* A timeline's value: the last point of the signaled run at its front, or with
 * DRM_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED, its last point. */
static int sync_query(struct util_sync_provider *p, uint32_t *handles, uint64_t *points,
                      uint32_t count, uint32_t flags) {
  struct desktop_device *device = provider_device(p);
  int error = 0;
  simple_mtx_lock(&device->sync_lock);
  for (uint32_t i = 0; i < count; i++) {
    struct desktop_syncobj *syncobj = syncobj_find(device, handles[i]);
    if (!syncobj) {
      error = EINVAL;
      break;
    }
    syncobj_prune(device, syncobj);
    uint64_t value = syncobj->signaled;
    for (uint32_t j = 0; j < syncobj->count; j++) {
      if (!(flags & DRM_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED) &&
          !fence_empty(&syncobj->points[j].fence))
        break;
      value = MAX2(value, syncobj->points[j].point);
    }
    points[i] = value;
  }
  simple_mtx_unlock(&device->sync_lock);
  return error ? fail(error) : 0;
}

static int sync_transfer(struct util_sync_provider *p, uint32_t destination,
                         uint64_t destination_point, uint32_t source, uint64_t source_point,
                         uint32_t flags) {
  struct desktop_device *device = provider_device(p);
  int error = 0;
  simple_mtx_lock(&device->sync_lock);
  struct desktop_syncobj *from = syncobj_find(device, source);
  struct desktop_syncobj *to = syncobj_find(device, destination);
  struct desktop_fence fence;
  if (!from || !to) {
    error = EINVAL;
  } else {
    syncobj_prune(device, from);
    if (!syncobj_fence(from, source_point, &fence))
      error = EINVAL;
    else if (syncobj_set(to, destination_point, fence))
      error = ENOMEM;
  }
  simple_mtx_unlock(&device->sync_lock);
  return error ? fail(error) : 0;
}

static struct util_sync_provider *sync_provider_create(struct desktop_device *device);

static struct util_sync_provider *sync_clone(struct util_sync_provider *p) {
  return sync_provider_create(provider_device(p));
}

static void sync_finalize(struct util_sync_provider *p) { free(p); }

static struct util_sync_provider *sync_provider_create(struct desktop_device *device) {
  struct desktop_sync_provider *provider = calloc(1, sizeof(*provider));
  if (!provider)
    return NULL;
  provider->device = device;
  provider->base = (struct util_sync_provider){
      .create = sync_create,
      .destroy = sync_destroy,
      .handle_to_fd = sync_handle_to_fd,
      .fd_to_handle = sync_fd_to_handle,
      .import_sync_file = sync_import_sync_file,
      .export_sync_file = sync_export_sync_file,
      .wait = sync_wait,
      .reset = sync_reset,
      .signal = sync_signal,
      .timeline_signal = sync_timeline_signal,
      .timeline_wait = sync_timeline_wait,
      .query = sync_query,
      .transfer = sync_transfer,
      .finalize = sync_finalize,
      .clone = sync_clone,
  };
  return &provider->base;
}

struct util_sync_provider *vdrm_desktop_get_sync(struct vdrm_device *vdev) {
  return sync_provider_create(to_desktop_device(vdev));
}

/* Waits until every syncobj point a submission on `timeline` depends on has been reached. The
 * service queues work only once its dependencies are met, so this waits in the process. Work on
 * the same timeline needs no wait, since a ring runs its submissions in order, as the DRM
 * scheduler does not wait for its own entity's fences. A sync file from elsewhere is waited for
 * until it is readable, rechecked at each slice. */
static int desktop_wait_dependencies(struct desktop_device *device,
                                     const struct vdrm_execbuf_params *p) {
  for (;;) {
    const uint32_t generation = desktop_gpu_progress_generation(device->context);
    bool waiting = false;
    int error = 0;

    simple_mtx_lock(&device->sync_lock);
    for (uint32_t i = 0; i < p->num_in_syncobjs && !waiting && !error; i++) {
      struct desktop_syncobj *syncobj = syncobj_find(device, p->in_syncobjs[i].handle);
      if (!syncobj) {
        error = EINVAL;
        break;
      }
      syncobj_prune(device, syncobj);
      struct desktop_fence fence;
      if (!syncobj_fence(syncobj, p->in_syncobjs[i].point, &fence)) {
        /* Not yet submitted: a submission waits for its dependencies to be. */
        waiting = true;
        break;
      }
      for (uint32_t j = 0; j < fence.count; j++)
        waiting |= fence.tokens[j].timeline != (uint32_t)p->ring_idx;
      waiting |= fence.external_count != 0;
      fence_free(&fence);
    }
    simple_mtx_unlock(&device->sync_lock);
    if (error)
      return -error;
    if (!waiting)
      return 0;
    desktop_gpu_wait_progress(device->context, generation, DESKTOP_WAIT_SLICE_NS);
  }
}

static void desktop_wait_token(struct desktop_device *device, const struct desktop_token *token) {
  for (;;) {
    const uint32_t generation = desktop_gpu_progress_generation(device->context);
    if (token_done(device, token))
      return;
    desktop_gpu_wait_progress(device->context, generation, UINT64_MAX);
  }
}

static int desktop_execbuf_locked(struct vdrm_device *vdev, struct vdrm_execbuf_params *p,
                                  void *command, unsigned size) {
  struct desktop_device *device = to_desktop_device(vdev);
  simple_mtx_assert_locked(&vdev->eb_lock);

  if (p->ring_idx < 0 || (uint32_t)p->ring_idx >= device->capabilities.max_timelines ||
      p->has_in_fence_fd)
    return -EINVAL;
  int error = desktop_wait_dependencies(device, p);
  if (error)
    return error;

  struct desktop_token token = {.timeline = p->ring_idx};
  if (desktop_gpu_submit(device->context, command, size, token.timeline, NULL, 0,
                         &token.completion)) {
    mesa_loge("vdrm: submitting %u bytes on timeline %u failed", size, token.timeline);
    return -EIO;
  }

  simple_mtx_lock(&device->sync_lock);
  device->last[token.timeline] = token.completion;
  for (uint32_t i = 0; i < p->num_out_syncobjs && !error; i++) {
    struct desktop_syncobj *syncobj = syncobj_find(device, p->out_syncobjs[i].handle);
    struct desktop_fence fence = {0};
    if (!syncobj || !fence_append(&fence, &token, 1))
      error = -EINVAL;
    else if (syncobj_set(syncobj, p->out_syncobjs[i].point, fence))
      error = -ENOMEM;
  }
  simple_mtx_unlock(&device->sync_lock);

  /* A caller wanting a fence waits for it at once, so the wait is made here. */
  if (p->needs_out_fence_fd) {
    desktop_wait_token(device, &token);
    p->fence_fd = -1;
  }
  return error;
}

static int desktop_flush_locked(struct vdrm_device *vdev, uintptr_t *fencep) {
  simple_mtx_assert_locked(&vdev->eb_lock);
  if (!vdev->reqbuf_len)
    return 0;

  struct vdrm_execbuf_params p = {0};
  int error = desktop_execbuf_locked(vdev, &p, vdev->reqbuf, vdev->reqbuf_len);
  if (error)
    return error;
  vdev->reqbuf_len = 0;
  vdev->reqbuf_cnt = 0;
  if (fencep)
    *fencep = (uintptr_t)to_desktop_device(vdev)->last[0];
  return 0;
}

static void desktop_wait_fence(struct vdrm_device *vdev, uintptr_t fence) {
  struct desktop_token token = {.timeline = 0, .completion = fence};
  desktop_wait_token(to_desktop_device(vdev), &token);
}

static desktop_gpu_resource *desktop_resource(struct desktop_device *device, uint32_t handle) {
  simple_mtx_lock(&device->handles_lock);
  desktop_gpu_resource *resource = _mesa_hash_table_u64_search(device->handles, handle);
  simple_mtx_unlock(&device->handles_lock);
  return resource;
}

static uint32_t desktop_add_handle(struct desktop_device *device, desktop_gpu_resource *resource) {
  simple_mtx_lock(&device->handles_lock);
  uint32_t handle = ++device->next_handle;
  _mesa_hash_table_u64_insert(device->handles, handle, resource);
  simple_mtx_unlock(&device->handles_lock);
  return handle;
}

/* The blob a descriptor from desktop_bo_export_dmabuf stands for, in this process or another,
 * attached to this context so its command ID names it here, as a dma-buf becomes a GEM handle.
 * Each import is a new handle, even for a blob already here. */
static uint32_t desktop_dmabuf_to_handle(struct vdrm_device *vdev, int fd) {
  struct desktop_device *device = to_desktop_device(vdev);
  desktop_gpu_resource *resource = desktop_gpu_resource_attach(device->context, fd);
  if (!resource)
    return 0;
  return desktop_add_handle(device, resource);
}

/* What lseek(SEEK_END) on a dma-buf gives amdgpu_bo_import: the blob's size. */
int64_t vdrm_bo_size(struct vdrm_device *vdev, uint32_t handle) {
  desktop_gpu_resource *resource = desktop_resource(to_desktop_device(vdev), handle);
  return resource ? (int64_t)desktop_gpu_resource_size(resource) : -1;
}

/* A descriptor standing for the blob, which DesktopOS gives in place of a dma-buf (see libgpu's
 * desktop_gpu_resource_export), for the window-system code to present it. */
static int desktop_bo_export_dmabuf(struct vdrm_device *vdev, uint32_t handle) {
  desktop_gpu_resource *resource = desktop_resource(to_desktop_device(vdev), handle);
  int descriptor = -1;
  if (!resource || desktop_gpu_resource_export(resource, &descriptor))
    return -EINVAL;
  return descriptor;
}

static uint32_t desktop_handle_to_res_id(struct vdrm_device *vdev, uint32_t handle) {
  desktop_gpu_resource *resource = desktop_resource(to_desktop_device(vdev), handle);
  return resource ? desktop_gpu_resource_command_id(resource) : 0;
}

/* Runs the request that makes the buffer, GEM_NEW, and then makes it a blob. */
static uint32_t desktop_bo_create(struct vdrm_device *vdev, size_t size, uint32_t blob_flags,
                                  uint64_t blob_id, uint32_t blob_hints,
                                  struct vdrm_ccmd_req *req) {
  struct desktop_device *device = to_desktop_device(vdev);
  simple_mtx_assert_locked(&vdev->eb_lock);

  struct vdrm_execbuf_params p = {0};
  if (desktop_execbuf_locked(vdev, &p, req, req->len))
    return 0;

  const uint32_t alignment = MAX2(device->capabilities.blob_alignment, 1);
  desktop_gpu_resource *resource = desktop_gpu_resource_create(
      device->context, VIRTGPU_BLOB_MEM_HOST3D, blob_flags & VIRTGPU_BLOB_FLAG_USE_MAPPABLE,
      blob_id, align64(size, alignment));
  if (!resource) {
    mesa_loge("vdrm: creating a %zu-byte blob failed", size);
    return 0;
  }

  return desktop_add_handle(device, resource);
}

/* The blob's use by the GPU is not tracked, so this waits for everything submitted so far. */
static int desktop_bo_wait(struct vdrm_device *vdev, uint32_t handle) {
  struct desktop_device *device = to_desktop_device(vdev);
  uint64_t last[DESKTOP_GPU_MAX_TIMELINES];
  simple_mtx_lock(&device->sync_lock);
  memcpy(last, device->last, sizeof(last));
  simple_mtx_unlock(&device->sync_lock);
  for (uint32_t timeline = 0; timeline < device->capabilities.max_timelines; timeline++) {
    if (last[timeline]) {
      struct desktop_token token = {timeline, last[timeline]};
      desktop_wait_token(device, &token);
    }
  }
  return 0;
}

static void *desktop_bo_map(struct vdrm_device *vdev, uint32_t handle, size_t size,
                            void *placed_addr) {
  struct desktop_device *device = to_desktop_device(vdev);
  void *address = NULL;
  simple_mtx_lock(&device->handles_lock);
  desktop_gpu_resource *resource = _mesa_hash_table_u64_search(device->handles, handle);
  struct desktop_mapping *mapping = _mesa_hash_table_u64_search(device->mappings, handle);
  if (mapping) {
    /* Already mapped: the same mapping, if it is where asked and large enough. */
    if ((!placed_addr || placed_addr == mapping->address) && size <= mapping->size) {
      mapping->count++;
      address = mapping->address;
    }
  } else if (resource) {
    size_t mapped = 0;
    address = desktop_gpu_resource_map(resource, placed_addr, &mapped);
    mapping = address && mapped >= size ? calloc(1, sizeof(*mapping)) : NULL;
    if (mapping) {
      *mapping = (struct desktop_mapping){.address = address, .size = mapped, .count = 1};
      _mesa_hash_table_u64_insert(device->mappings, handle, mapping);
    } else if (address) {
      desktop_gpu_resource_unmap(resource);
      address = NULL;
    }
  }
  simple_mtx_unlock(&device->handles_lock);
  return address;
}

int vdrm_bo_unmap(struct vdrm_device *vdev, uint32_t handle) {
  struct desktop_device *device = to_desktop_device(vdev);
  int result = -EINVAL;
  simple_mtx_lock(&device->handles_lock);
  desktop_gpu_resource *resource = _mesa_hash_table_u64_search(device->handles, handle);
  struct desktop_mapping *mapping = _mesa_hash_table_u64_search(device->mappings, handle);
  if (resource && mapping) {
    result = 0;
    if (!--mapping->count) {
      _mesa_hash_table_u64_remove(device->mappings, handle);
      free(mapping);
      result = desktop_gpu_resource_unmap(resource);
    }
  }
  simple_mtx_unlock(&device->handles_lock);
  return result;
}

static void desktop_bo_close(struct vdrm_device *vdev, uint32_t handle) {
  struct desktop_device *device = to_desktop_device(vdev);

  /* Buffered commands may name the buffer, so they reach the service before it goes. */
  if (vdev->reqbuf_len) {
    simple_mtx_lock(&vdev->eb_lock);
    desktop_flush_locked(vdev, NULL);
    simple_mtx_unlock(&vdev->eb_lock);
  }

  simple_mtx_lock(&device->handles_lock);
  desktop_gpu_resource *resource = _mesa_hash_table_u64_search(device->handles, handle);
  if (resource)
    _mesa_hash_table_u64_remove(device->handles, handle);
  /* Destroying the resource undoes its mapping. */
  free(_mesa_hash_table_u64_search(device->mappings, handle));
  _mesa_hash_table_u64_remove(device->mappings, handle);
  simple_mtx_unlock(&device->handles_lock);
  desktop_gpu_resource_destroy(resource);
}

static void desktop_close(struct vdrm_device *vdev) {
  struct desktop_device *device = to_desktop_device(vdev);

  hash_table_u64_foreach(device->handles, entry) desktop_gpu_resource_destroy(entry.data);
  _mesa_hash_table_u64_destroy(device->handles);
  hash_table_u64_foreach(device->mappings, entry) free(entry.data);
  _mesa_hash_table_u64_destroy(device->mappings);
  hash_table_u64_foreach(device->syncobjs, entry) {
    syncobj_clear(entry.data);
    free(entry.data);
  }
  _mesa_hash_table_u64_destroy(device->syncobjs);
  simple_mtx_destroy(&device->handles_lock);
  simple_mtx_destroy(&device->sync_lock);

  desktop_gpu_resource_destroy(device->shmem);
  desktop_gpu_context_destroy(device->context);
  desktop_gpu_close(device->gpu);
}

static const struct vdrm_device_funcs funcs = {
    .flush_locked = desktop_flush_locked,
    .wait_fence = desktop_wait_fence,
    .execbuf_locked = desktop_execbuf_locked,
    .dmabuf_to_handle = desktop_dmabuf_to_handle,
    .handle_to_res_id = desktop_handle_to_res_id,
    .bo_create = desktop_bo_create,
    .bo_wait = desktop_bo_wait,
    .bo_map = desktop_bo_map,
    .bo_export_dmabuf = desktop_bo_export_dmabuf,
    .bo_close = desktop_bo_close,
    .close = desktop_close,
};

struct vdrm_device *vdrm_desktop_connect(uint32_t context_type);

/* The libgpu protocol whose capset has `context_type`, and the name its contexts take. */
static bool desktop_protocol(uint32_t context_type, uint32_t *protocol, const char **name) {
  switch (context_type) {
  case VIRTGPU_DRM_CONTEXT_AMDGPU:
    *protocol = DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE;
    *name = "mesa-amdgpu";
    return true;
  case DESKTOP_ASAHI_CONTEXT_TYPE:
    *protocol = DESKTOP_GPU_PROTOCOL_ASAHI_NATIVE;
    *name = "mesa-asahi";
    return true;
  case DESKTOP_XE_CONTEXT_TYPE:
    *protocol = DESKTOP_GPU_PROTOCOL_XE_NATIVE;
    *name = "mesa-intel";
    return true;
  default:
    return false;
  }
}

/* The first GPU speaking the native-context protocol of `context_type`, if its capset is for it. */
struct vdrm_device *vdrm_desktop_connect(uint32_t context_type) {
  uint32_t protocol = 0;
  const char *name = NULL;
  if (!desktop_protocol(context_type, &protocol, &name))
    return NULL;
  desktop_gpu *gpu = desktop_gpu_open(protocol);
  if (!gpu)
    return NULL;

  struct desktop_device *device = calloc(1, sizeof(*device));
  if (!device) {
    desktop_gpu_close(gpu);
    return NULL;
  }
  device->gpu = gpu;
  simple_mtx_init(&device->handles_lock, mtx_plain);
  simple_mtx_init(&device->sync_lock, mtx_plain);
  device->handles = _mesa_hash_table_u64_create(NULL);
  device->mappings = _mesa_hash_table_u64_create(NULL);
  device->syncobjs = _mesa_hash_table_u64_create(NULL);

  struct vdrm_device *vdev = &device->base;
  vdev->funcs = &funcs;
  if (desktop_gpu_get_capabilities(gpu, &device->capabilities) || !device->capabilities.capset) {
    mesa_loge("vdrm: the GPU reports no capabilities");
    goto fail;
  }
  memcpy(&vdev->caps, device->capabilities.capset,
         MIN2(device->capabilities.capset_size, sizeof(vdev->caps)));
  /* Another context type is some other driver's to probe for. */
  if (vdev->caps.context_type != context_type)
    goto fail;

  device->capabilities.max_timelines =
      MIN2(device->capabilities.max_timelines, DESKTOP_GPU_MAX_TIMELINES);
  device->context = desktop_gpu_context_create(gpu, name, device->capabilities.max_timelines);
  if (!device->context) {
    mesa_loge("vdrm: creating a GPU context failed");
    goto fail;
  }

  device->shmem =
      desktop_gpu_resource_create(device->context, VIRTGPU_BLOB_MEM_HOST3D,
                                  VIRTGPU_BLOB_FLAG_USE_MAPPABLE, 0, DESKTOP_SHMEM_SIZE);
  size_t mapped = 0;
  vdev->shmem = device->shmem ? desktop_gpu_resource_map(device->shmem, NULL, &mapped) : NULL;
  if (!vdev->shmem || vdev->shmem->rsp_mem_offset >= mapped) {
    mesa_loge("vdrm: mapping the response memory failed");
    goto fail;
  }
  vdev->rsp_mem = (uint8_t *)vdev->shmem + vdev->shmem->rsp_mem_offset;
  vdev->rsp_mem_len = mapped - vdev->shmem->rsp_mem_offset;
  return vdev;

fail:
  desktop_close(vdev);
  free(device);
  return NULL;
}
