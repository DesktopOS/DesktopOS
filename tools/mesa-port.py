#!/usr/bin/env python3
"""Build the pinned Mesa Vulkan ICDs against the DesktopOS user runtime: Venus on every
architecture, and RADV on x86-64."""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import shutil
import subprocess


def replace_once(path: pathlib.Path, before: str, after: str) -> None:
    original = path.read_text()
    if original.count(before) != 1:
        raise SystemExit(f"Mesa port patch no longer matches {path}")
    path.unlink()
    path.write_text(original.replace(before, after))


def link_tree(source: pathlib.Path, destination: pathlib.Path) -> None:
    shutil.copytree(
        source,
        destination,
        copy_function=os.link,
        ignore=shutil.ignore_patterns(".git"),
        symlinks=True,
    )


def copy_source(root: pathlib.Path, destination: pathlib.Path, ports: pathlib.Path, radv: bool) -> None:
    shutil.rmtree(destination, ignore_errors=True)
    link_tree(root / "external/mesa", destination)
    backend = ports / "vn_renderer_desktop.c"

    vulkan = destination / "src/virtio/vulkan"
    shutil.copyfile(backend, vulkan / "vn_renderer_desktop.c")
    replace_once(
        vulkan / "meson.build",
        "libvn_files += files('vn_renderer_vtest.c')",
        "libvn_files += files('vn_renderer_desktop.c')",
    )
    replace_once(
        vulkan / "meson.build",
        "vn_c_args = [\n  no_override_init_args,",
        "vn_c_args = [\n  '-DVN_USE_DESKTOP_RENDERER',\n  no_override_init_args,",
    )
    renderer = vulkan / "vn_renderer.h"
    replace_once(
        renderer,
        "VkResult\nvn_renderer_create_vtest(struct vn_instance *instance,\n"
        "                         const VkAllocationCallbacks *alloc,\n"
        "                         struct vn_renderer **renderer);",
        "VkResult\nvn_renderer_create_desktop(struct vn_instance *instance,\n"
        "                           const VkAllocationCallbacks *alloc,\n"
        "                           struct vn_renderer **renderer);",
    )
    replace_once(
        renderer,
        "{\n#ifdef HAVE_LIBDRM\n   VkResult result;",
        "{\n#ifdef VN_USE_DESKTOP_RENDERER\n"
        "   return vn_renderer_create_desktop(instance, alloc, renderer);\n"
        "#elif defined(HAVE_LIBDRM)\n   VkResult result;",
    )
    replace_once(
        renderer,
        "#else\n   return vn_renderer_create_vtest(instance, alloc, renderer);\n#endif\n}",
        "#else\n   return VK_ERROR_INITIALIZATION_FAILED;\n#endif\n}",
    )
    replace_once(
        destination / "include/drm-uapi/drm.h",
        "#if defined(__GNU__)\n#include <sys/ioctl.h>",
        "#if defined(__GNU__) || defined(__managarm__)\n#include <sys/ioctl.h>",
    )
    common = vulkan / "vn_common.h"
    replace_once(
        common,
        "#if DETECT_OS_WINDOWS\n#include <processthreadsapi.h>\n#else\n#include <sys/syscall.h>",
        "#if DETECT_OS_WINDOWS\n#include <processthreadsapi.h>\n#else\n"
        "#if DETECT_OS_MANAGARM\n#include <unistd.h>\n#else\n"
        "#include <sys/syscall.h>\n#endif",
    )
    replace_once(
        common,
        "#if DETECT_OS_ANDROID\n   return gettid();",
        "#if DETECT_OS_ANDROID || DETECT_OS_MANAGARM\n   return gettid();",
    )
    libsync = destination / "src/util/libsync.h"
    replace_once(
        libsync,
        "#if DETECT_OS_ANDROID\n/* On Android, rely on the system's libsync",
        "#if DETECT_OS_MANAGARM\n"
        "struct sync_file_info { int unused; };\n"
        "static inline int sync_wait(int fd, int timeout)\n"
        "{ (void)fd; (void)timeout; errno = ENOTSUP; return -1; }\n"
        "static inline int sync_merge(const char *name, int fd1, int fd2)\n"
        "{ (void)name; (void)fd1; (void)fd2; errno = ENOTSUP; return -1; }\n"
        "static inline bool sync_valid_fd(int fd)\n"
        "{ (void)fd; return false; }\n"
        "static inline struct sync_file_info *sync_file_info(int32_t fd)\n"
        "{ (void)fd; return NULL; }\n"
        "#elif DETECT_OS_ANDROID\n/* On Android, rely on the system's libsync",
    )
    replace_once(
        libsync,
        "#endif /* DETECT_OS_ANDROID */",
        "#endif /* platform libsync */",
    )
    call_once = destination / "src/util/u_call_once.c"
    replace_once(
        call_once,
        "static thread_local struct util_call_once_context_t call_once_context;\n\n"
        "static void\nutil_call_once_data_slow_once(void)\n{\n"
        "   struct util_call_once_context_t *once_context = &call_once_context;\n"
        "   once_context->func(once_context->data);\n}\n\n"
        "void\nutil_call_once_data_slow(once_flag *once, util_call_once_data_func func, const void *data)\n{\n"
        "   struct util_call_once_context_t *once_context = &call_once_context;\n"
        "   once_context->data = data;\n"
        "   once_context->func = func;\n"
        "   call_once(once, util_call_once_data_slow_once);\n}",
        "static once_flag call_once_key_once = ONCE_FLAG_INIT;\n"
        "static tss_t call_once_key;\n\n"
        "static void\nutil_call_once_key_init(void)\n{\n"
        "   assert(tss_create(&call_once_key, NULL) == thrd_success);\n}\n\n"
        "static void\nutil_call_once_data_slow_once(void)\n{\n"
        "   struct util_call_once_context_t *once_context = tss_get(call_once_key);\n"
        "   assert(once_context);\n"
        "   once_context->func(once_context->data);\n}\n\n"
        "void\nutil_call_once_data_slow(once_flag *once, util_call_once_data_func func, const void *data)\n{\n"
        "   call_once(&call_once_key_once, util_call_once_key_init);\n"
        "   struct util_call_once_context_t once_context = { data, func };\n"
        "   void *previous = tss_get(call_once_key);\n"
        "   assert(tss_set(call_once_key, &once_context) == thrd_success);\n"
        "   call_once(once, util_call_once_data_slow_once);\n"
        "   assert(tss_set(call_once_key, previous) == thrd_success);\n"
        "}",
    )

    ring = vulkan / "vn_ring.c"
    replace_once(
        ring,
        '#include "vn_ring.h"',
        '#include "vn_ring.h"\n\n#include <gpu/native.h>',
    )
    replace_once(
        ring,
        "   return atomic_load_explicit(ring->shared.head, memory_order_acquire);",
        "   desktop_gpu_mapping_invalidate((void *)ring->shared.head,\n"
        "                                  sizeof(*ring->shared.head));\n"
        "   return atomic_load_explicit(ring->shared.head, memory_order_acquire);",
    )
    replace_once(
        ring,
        "   return atomic_store_explicit(ring->shared.tail, ring->cur,\n"
        "                                memory_order_seq_cst);",
        "   atomic_store_explicit(ring->shared.tail, ring->cur, memory_order_seq_cst);\n"
        "   desktop_gpu_mapping_writeback((void *)ring->shared.tail,\n"
        "                                 sizeof(*ring->shared.tail));",
    )
    replace_once(
        ring,
        "   return atomic_load_explicit(ring->shared.status, memory_order_seq_cst);",
        "   desktop_gpu_mapping_invalidate((void *)ring->shared.status,\n"
        "                                  sizeof(*ring->shared.status));\n"
        "   return atomic_load_explicit(ring->shared.status, memory_order_seq_cst);",
    )
    replace_once(
        ring,
        "   atomic_fetch_and_explicit(ring->shared.status, ~mask,\n                             memory_order_seq_cst);",
        "   desktop_gpu_mapping_invalidate((void *)ring->shared.status,\n"
        "                                  sizeof(*ring->shared.status));\n"
        "   atomic_fetch_and_explicit(ring->shared.status, ~mask,\n"
        "                             memory_order_seq_cst);\n"
        "   desktop_gpu_mapping_writeback((void *)ring->shared.status,\n"
        "                                 sizeof(*ring->shared.status));",
    )
    replace_once(
        ring,
        "      memcpy(ring->shared.buffer + offset, data, size);",
        "      memcpy(ring->shared.buffer + offset, data, size);\n"
        "      desktop_gpu_mapping_writeback(ring->shared.buffer + offset, size);",
    )
    replace_once(
        ring,
        "      memcpy(ring->shared.buffer + offset, data, s);\n      memcpy(ring->shared.buffer, data + s, size - s);",
        "      memcpy(ring->shared.buffer + offset, data, s);\n"
        "      desktop_gpu_mapping_writeback(ring->shared.buffer + offset, s);\n"
        "      memcpy(ring->shared.buffer, data + s, size - s);\n"
        "      desktop_gpu_mapping_writeback(ring->shared.buffer, size - s);",
    )
    replace_once(
        ring,
        "   memset(shared, 0, layout->shmem_size);",
        "   memset(shared, 0, layout->shmem_size);\n"
        "   if (desktop_gpu_mapping_writeback(shared, layout->shmem_size)) {\n"
        "      vn_renderer_shmem_unref(instance->renderer, ring->shmem);\n"
        "      vk_free(alloc, ring);\n"
        "      return NULL;\n"
        "   }",
    )
    replace_once(
        ring,
        "         vn_ring_wait_seqno(ring, submit->ring_seqno);",
        "         vn_ring_wait_seqno(ring, submit->ring_seqno);\n"
        "         desktop_gpu_mapping_invalidate(reply_ptr, submit->reply_size);",
    )

    # Mesa trusts the C library's <threads.h> only on Android, and otherwise declares its own C11
    # thread types and constants and builds its own functions over pthreads. mlibc defines those
    # functions too, and the linker takes them from libbase.so rather than Mesa's archive, so Mesa
    # passed its numbering to mlibc's functions: its mtx_plain is mlibc's mtx_recursive, and its
    # thrd_busy and thrd_error are swapped. Mesa uses mlibc's C11 threads instead.
    replace_once(
        destination / "meson.build",
        "  if with_platform_android\n    # Current only Android's c11 <threads.h> are verified",
        "  if with_platform_android or host_machine.system() == 'managarm'\n"
        "    # Current only Android's c11 <threads.h> are verified",
    )
    # Android's mtx_t is pthread_mutex_t itself. mlibc's is a distinct type over the same object,
    # which mlibc's pthread and C11 functions both reach through __mlibc_mutex.
    monotonic = destination / "src/util/cnd_monotonic.c"
    replace_once(
        monotonic,
        "pthread_cond_timedwait(&cond->cond, mtx, abs_time);",
        "pthread_cond_timedwait(&cond->cond, (pthread_mutex_t *)mtx, abs_time);",
    )
    replace_once(
        monotonic,
        "pthread_cond_wait(&cond->cond, mtx)",
        "pthread_cond_wait(&cond->cond, (pthread_mutex_t *)mtx)",
    )
    patch_simple_mtx(destination)
    patch_libdrm(root, destination)
    if radv:
        patch_radv(root, destination, ports)


def patch_simple_mtx(destination: pathlib.Path) -> None:
    """Mesa has no futex for this system, so simple_mtx wraps a C11 mutex. mlibc's mtx_lock
    fails at once when its caller already holds the mutex, and simple_mtx ignores that, so the
    caller would go on unlocked and its unlock would release the first holder's lock. A lock
    records where it was taken and released, a failed lock aborts naming both acquisitions, and a
    failed held-lock check names its caller and the last release."""
    header = destination / "src/util/simple_mtx.h"
    replace_once(
        header,
        "typedef struct simple_mtx_t {\n   util_once_flag flag;\n   mtx_t mtx;\n} simple_mtx_t;",
        "typedef struct simple_mtx_t {\n   util_once_flag flag;\n   mtx_t mtx;\n"
        "   const char *held_at;\n   int held_line;\n"
        "   const char *released_at;\n   int released_line;\n} simple_mtx_t;",
    )
    replace_once(
        header,
        "static inline void\nsimple_mtx_lock(simple_mtx_t *mtx)\n{\n"
        "   _simple_mtx_init_with_once(mtx);\n   mtx_lock(&mtx->mtx);\n}\n\n"
        "static inline void\nsimple_mtx_unlock(simple_mtx_t *mtx)\n{\n"
        "   _simple_mtx_init_with_once(mtx);\n   mtx_unlock(&mtx->mtx);\n}\n\n"
        "static inline void\nsimple_mtx_assert_locked(simple_mtx_t *mtx)\n{\n"
        "#ifndef NDEBUG\n   _simple_mtx_init_with_once(mtx);\n"
        "   /* NOTE: this would not work for recursive mutexes, but\n"
        "    * mtx_t doesn't support those\n    */\n"
        "   int ret = mtx_trylock(&mtx->mtx);\n   assert(ret == thrd_busy);\n"
        "   if (ret == thrd_success)\n      mtx_unlock(&mtx->mtx);\n"
        "#else\n   (void)mtx;\n#endif\n}",
        "void _simple_mtx_fail(const simple_mtx_t *mtx, const char *what, const char *file, "
        "int line);\n\n"
        "static inline void\n_simple_mtx_lock(simple_mtx_t *mtx, const char *file, int line)\n{\n"
        "   _simple_mtx_init_with_once(mtx);\n"
        "   if (mtx_lock(&mtx->mtx) != thrd_success)\n"
        '      _simple_mtx_fail(mtx, "could not be locked", file, line);\n'
        "   mtx->held_at = file;\n   mtx->held_line = line;\n}\n\n"
        "static inline void\n_simple_mtx_unlock(simple_mtx_t *mtx, const char *file, int line)\n{\n"
        "   _simple_mtx_init_with_once(mtx);\n"
        "   mtx->released_at = file;\n   mtx->released_line = line;\n"
        "   mtx_unlock(&mtx->mtx);\n}\n\n"
        "static inline void\n_simple_mtx_assert_locked(simple_mtx_t *mtx, const char *file, int line)\n{\n"
        "#ifndef NDEBUG\n   _simple_mtx_init_with_once(mtx);\n"
        "   int ret = mtx_trylock(&mtx->mtx);\n"
        "   if (ret == thrd_success) {\n      mtx_unlock(&mtx->mtx);\n"
        '      _simple_mtx_fail(mtx, "is not held", file, line);\n   }\n'
        "#else\n   (void)mtx;\n#endif\n}\n\n"
        "#define simple_mtx_lock(mtx) _simple_mtx_lock((mtx), __FILE__, __LINE__)\n"
        "#define simple_mtx_unlock(mtx) _simple_mtx_unlock((mtx), __FILE__, __LINE__)\n"
        "#define simple_mtx_assert_locked(mtx) _simple_mtx_assert_locked((mtx), __FILE__, __LINE__)",
    )
    source = destination / "src/util/simple_mtx.c"
    replace_once(
        source,
        '#include "simple_mtx.h"\n',
        '#include "simple_mtx.h"\n\n#include <stdio.h>\n#include <stdlib.h>\n',
    )
    replace_once(
        source,
        "   mtx->flag = flag;\n",
        "   mtx->flag = flag;\n   mtx->held_at = NULL;\n   mtx->released_at = NULL;\n",
    )
    replace_once(
        source,
        "void\nsimple_mtx_destroy(simple_mtx_t *mtx)",
        "void\n_simple_mtx_fail(const simple_mtx_t *mtx, const char *what, const char *file, int line)\n{\n"
        '   fprintf(stderr, "simple_mtx %p %s at %s:%d; last taken at %s:%d, last released at %s:%d\\n",\n'
        "           (const void *)mtx, what, file, line,\n"
        '           mtx->held_at ? mtx->held_at : "(never)", mtx->held_line,\n'
        '           mtx->released_at ? mtx->released_at : "(never)", mtx->released_line);\n'
        "   fflush(stderr);\n   abort();\n}\n\n"
        "void\nsimple_mtx_destroy(simple_mtx_t *mtx)",
    )


def patch_libdrm(root: pathlib.Path, destination: pathlib.Path) -> None:
    # libdrm comes from the pinned submodule, built as Mesa's own libdrm subproject. The wrap
    # still says which dependencies the subproject provides; a directory already there is used
    # rather than downloaded.
    replace_once(
        destination / "subprojects/libdrm.wrap",
        "directory = libdrm-2.4.133",
        "directory = libdrm",
    )
    link_tree(root / "external/libdrm", destination / "subprojects/libdrm")
    replace_once(
        destination / "subprojects/libdrm/include/drm/drm.h",
        "#include <stdint.h>\n#include <sys/ioccom.h>",
        "#include <stdint.h>\n#if defined(__managarm__)\n#include <sys/ioctl.h>\n#else\n"
        "#include <sys/ioccom.h>\n#endif",
    )
    replace_once(
        destination / "subprojects/libdrm/xf86drm.h",
        "#if defined(__linux__)\n\n#define DRM_IOCTL_NR(n)",
        "#if defined(__linux__) || defined(__managarm__)\n\n#include <sys/ioctl.h>\n#define DRM_IOCTL_NR(n)",
    )
    # With libdrm present, the WSI builds its DRM support, whose dma-buf header takes managarm for
    # Linux and wants Linux's uapi headers; it gets the portable definitions drm.h uses instead.
    replace_once(
        destination / "include/drm-uapi/dma-buf.h",
        "#if defined(__linux__) || defined(__managarm__)\n\n#include <linux/types.h>",
        "#if defined(__linux__)\n\n#include <linux/types.h>",
    )


def patch_radv(root: pathlib.Path, destination: pathlib.Path, ports: pathlib.Path) -> None:
    # RADV learns what its syncobjs can do by trying one through a DRM provider over its file
    # descriptor. There is none here, so every attempt failed and no sync type could back a fence.
    # The device's own provider, vdrm_desktop.c's through amdgpu_virtio, is the one its syncobjs use.
    replace_once(
        destination / "src/amd/vulkan/winsys/amdgpu/radv_amdgpu_winsys.c",
        "   info->syncobj_sync_type = vk_drm_syncobj_get_type(fd);",
        "   info->syncobj_sync_type =\n"
        "      is_virtio ? vk_drm_syncobj_get_type_from_provider(ac_drm_device_get_sync_provider(dev))\n"
        "                : vk_drm_syncobj_get_type(fd);",
    )

    # vdrm's transport is libgpu in place of a virtio-gpu device node or a vtest pipe.
    vdrm = destination / "src/virtio/vdrm"
    shutil.copyfile(ports / "vdrm_desktop.c", vdrm / "vdrm_desktop.c")
    replace_once(
        vdrm / "meson.build",
        "    'vdrm_virtgpu.c',\n    'vdrm_vpipe.c',",
        "    'vdrm_desktop.c',",
    )
    replace_once(
        vdrm / "vdrm.c",
        "struct vdrm_device * vdrm_virtgpu_connect(int fd, uint32_t context_type);\n"
        "struct vdrm_device * vdrm_vpipe_connect(uint32_t context_type);",
        "struct vdrm_device * vdrm_desktop_connect(uint32_t context_type);",
    )
    replace_once(
        vdrm / "vdrm.c",
        "   if (fd >= 0) {\n      vdev = vdrm_virtgpu_connect(fd, context_type);\n   } else {\n"
        "      vdev = vdrm_vpipe_connect(context_type);\n   }",
        "   (void)fd;\n   vdev = vdrm_desktop_connect(context_type);",
    )
    replace_once(
        vdrm / "vdrm.h",
        "struct util_sync_provider *vdrm_vpipe_get_sync(struct vdrm_device *vdrm);",
        "struct util_sync_provider *vdrm_desktop_get_sync(struct vdrm_device *vdrm);",
    )
    replace_once(
        destination / "src/amd/common/virtio/amdgpu_virtio_device.c",
        "   *p = vdrm_vpipe_get_sync(dev->vdev);",
        "   *p = vdrm_desktop_get_sync(dev->vdev);",
    )
    # A blob's mapping is libgpu's, in its own region of the address space, so it is undone
    # through vdrm rather than munmap.
    replace_once(
        vdrm / "vdrm.h",
        "static inline int\nvdrm_bo_export_dmabuf(",
        "int vdrm_bo_unmap(struct vdrm_device *vdev, uint32_t handle);\n\nstatic inline int\nvdrm_bo_export_dmabuf(",
    )
    bo = destination / "src/amd/common/virtio/amdgpu_virtio_bo.c"
    replace_once(
        bo,
        "      int r = os_munmap(hb->cpu_addr, hb->alloc_size);",
        "      int r = vdrm_bo_unmap(dev->vdev, hb->handle);",
    )
    replace_once(
        bo,
        "      r = os_munmap(bo->host_blob->cpu_addr, bo->host_blob->alloc_size);",
        "      r = vdrm_bo_unmap(dev->vdev, bo->host_blob->handle);",
    )

    # vdrm's protocol headers include libdrm's amdgpu.h, which the subproject exposes only
    # through libdrm_amdgpu.
    replace_once(
        vdrm / "meson.build",
        "  dependencies: [\n    dep_libdrm,",
        "  dependencies: [\n    dep_libdrm,\n    dep_libdrm_amdgpu,",
    )

    # ACO leans on libstdc++'s transitive includes.
    replace_once(
        destination / "src/amd/compiler/aco_util.h",
        "#include <array>\n",
        "#include <algorithm>\n#include <array>\n",
    )

    # The Loader cannot give a library loaded into a running process thread-local storage, so
    # ACO's one thread-local, the program whose instructions it is allocating, becomes a
    # thread-specific key, as u_call_once's does for Venus.
    aco = destination / "src/amd/compiler/aco_ir.cpp"
    replace_once(
        aco,
        "thread_local aco::monotonic_buffer_resource* instruction_buffer = nullptr;",
        "static once_flag instruction_buffer_once = ONCE_FLAG_INIT;\n"
        "static tss_t instruction_buffer_key;\n\n"
        "static void\ninstruction_buffer_init(void)\n{\n"
        "   ASSERTED int created = tss_create(&instruction_buffer_key, NULL);\n"
        "   assert(created == thrd_success);\n}",
    )
    replace_once(
        aco,
        "   instruction_buffer = &program->m;",
        "   call_once(&instruction_buffer_once, instruction_buffer_init);\n"
        "   ASSERTED int set = tss_set(instruction_buffer_key, &program->m);\n"
        "   assert(set == thrd_success);",
    )
    replace_once(
        aco,
        "   void* data = instruction_buffer->allocate(total_size, alignof(uint32_t));",
        "   void* data = static_cast<aco::monotonic_buffer_resource*>(tss_get(instruction_buffer_key))\n"
        "                   ->allocate(total_size, alignof(uint32_t));",
    )

    # RADV finds its device through libgpu rather than DRM nodes, and reaches it only through
    # amdgpu_virtio, with no file descriptor, as it does for AMD_FORCE_VPIPE.
    radv = destination / "src/amd/vulkan"
    shutil.copyfile(ports / "radv_desktop.c", radv / "radv_desktop.c")
    replace_once(
        radv / "meson.build",
        "if with_amdgpu_virtio\n  radv_flags += '-DHAVE_AMDGPU_VIRTIO'\nendif",
        "if with_amdgpu_virtio\n  radv_flags += ['-DHAVE_AMDGPU_VIRTIO', '-DRADV_DESKTOP']\n"
        "  libradv_files += files('radv_desktop.c')\nendif",
    )
    replace_once(
        radv / "radv_instance.c",
        "   instance->vk.physical_devices.try_create_for_drm = create_drm_physical_device;",
        "   instance->vk.physical_devices.enumerate = radv_desktop_enumerate;",
    )
    replace_once(
        radv / "radv_physical_device.h",
        "VkResult create_drm_physical_device(",
        "VkResult radv_desktop_enumerate(struct vk_instance *vk_instance);\n\n"
        "VkResult radv_physical_device_try_create(struct radv_instance *instance, struct _drmDevice *drm_device,\n"
        "                                         struct radv_physical_device **pdev_out);\n\n"
        "VkResult create_drm_physical_device(",
    )
    physical = radv / "radv_physical_device.c"
    replace_once(
        physical,
        "static VkResult\nradv_physical_device_try_create(",
        "VkResult\nradv_physical_device_try_create(",
    )
    replace_once(
        physical,
        "   fd = open(path, O_RDWR | O_CLOEXEC);\n   if (fd < 0) {\n"
        '      return vk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER, "Could not open device %s: %m", path);',
        "#ifdef RADV_DESKTOP\n   drm_device_type = RADV_DRM_DEVICE_AMDGPU_VPIPE;\n   (void)path;\n   (void)version;\n"
        "#else\n"
        "   fd = open(path, O_RDWR | O_CLOEXEC);\n   if (fd < 0) {\n"
        '      return vk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER, "Could not open device %s: %m", path);',
    )
    replace_once(
        physical,
        "   drmFreeVersion(version);\n\n   if (instance->debug_flags & RADV_DEBUG_STARTUP)",
        "   drmFreeVersion(version);\n#endif\n\n   if (instance->debug_flags & RADV_DEBUG_STARTUP)",
    )


def cross_flags(root: pathlib.Path, root_build: pathlib.Path, arch: str) -> list[str]:
    target = "aarch64-unknown-elf" if arch == "aarch64" else "x86_64-pc-elf"
    arch_flag = "-march=armv8-a" if arch == "aarch64" else "-march=x86-64"
    paths = [
        root / "common-include",
        root_build / "common-include",
        root / "user-include",
        root_build / "external/libcxx-user",
        root / "external/libcxx-user/override",
        root / "external/llvm-project/libcxx/include",
        root / "external/llvm-project/libcxxabi/include",
        root / "external/llvm-project/libunwind/include",
        root / "library/base/mlibc/include",
        root / "external/mlibc/options/internal/include",
        root / f"external/mlibc/options/internal/{arch}-include",
        root / "external/mlibc/options/ansi/include",
        root / "external/mlibc/options/posix/include",
        root / "external/mlibc/options/elf/include",
        root / "external/mlibc/options/lsb/include",
        root / "external/mlibc/options/rtld/include",
        root / f"external/mlibc/options/rtld/{arch}",
        root / "external/mlibc/options/rtld/generic",
        root / "external/mlibc/sysdeps/generic-helpers/include",
        root / "external/mimalloc/include",
        root_build / "external",
    ]
    return [
        "-target",
        target,
        arch_flag,
        "-O3",
        "-g",
        "-fPIC",
        "-ffreestanding",
        "-nostdlibinc",
        "-fno-stack-protector",
        "-funwind-tables",
        "-ffunction-sections",
        "-fdata-sections",
        "-D_LIBUNWIND_IS_NATIVE_ONLY",
        "-D__managarm__=1",
        "-D_GNU_SOURCE",
    ] + ["-I" + str(path) for path in paths]


def write_cross_file(path: pathlib.Path, root: pathlib.Path, root_build: pathlib.Path, arch: str) -> None:
    flags = cross_flags(root, root_build, arch)
    libraries = [
        root_build / "library/gpu/libgpu.so",
        root_build / "library/base-cpp/libbase-cpp.so",
        root_build / "library/cxx/libc++.so",
        root_build / "library/base/libbase.so",
        # Builtins the compiler calls on its own, such as __cpu_model for addrlib's
        # __builtin_cpu_supports.
        root_build / "library/compiler-rt/libclang_rt.builtins.a",
    ]
    link_flags = [
        "-target",
        "aarch64-unknown-elf" if arch == "aarch64" else "x86_64-pc-elf",
        "-nostdlib",
        "-Wl,-shared",
        "-Wl,-Bdynamic",
        "--ld-path=/opt/homebrew/bin/ld.lld",
        "-Wl,-z,max-page-size=0x1000",
        "-Wl,-z,defs",
        "-Wl,--allow-shlib-undefined",
    ] + [str(library) for library in libraries]
    path.write_text(
        # The system the C library's headers are written for; Mesa and libdrm enable DRM for it.
        "[host_machine]\n"
        "system = 'managarm'\n"
        "\n[built-in options]\n"
        f"c_args = {flags!r}\n"
        f"cpp_args = {flags!r}\n"
        f"c_link_args = {link_flags!r}\n"
        f"cpp_link_args = {link_flags!r}\n"
        "b_lundef = false\n"
        "b_asneeded = false\n"
        "b_staticpic = true\n"
        "\n[properties]\n"
        "has_function_clock_gettime = true\n"
    )


def write_manifest(path: pathlib.Path, library: str) -> None:
    path.write_text(
        json.dumps(
            {
                "file_format_version": "1.0.0",
                "ICD": {
                    "library_path": f"/Desktop/Libraries/{library}",
                    "api_version": "1.4.354",
                },
            },
            indent=2,
        )
        + "\n"
    )


def install(built: pathlib.Path, output: pathlib.Path, objcopy: str) -> None:
    """Copies a built library out, its debug data split into a companion .dbg as
    link-and-split.py does for the rest of the system."""
    debug = output.with_name(output.name + ".dbg")
    shutil.copyfile(built, output)
    subprocess.run([objcopy, "--only-keep-debug", str(output), str(debug)], check=True)
    subprocess.run([objcopy, "--strip-debug", "--strip-unneeded", str(output)], check=True)
    subprocess.run([objcopy, "--add-gnu-debuglink=" + str(debug), str(output)], check=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=pathlib.Path, required=True)
    parser.add_argument("--root-build", type=pathlib.Path, required=True)
    parser.add_argument("--work", type=pathlib.Path, required=True)
    parser.add_argument("--arch", choices=("aarch64", "x86_64"), required=True)
    parser.add_argument("--ports", type=pathlib.Path, required=True)
    parser.add_argument("--objcopy", required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--manifest", type=pathlib.Path, required=True)
    # RADV, built when these are given.
    parser.add_argument("--radv-output", type=pathlib.Path)
    parser.add_argument("--radv-manifest", type=pathlib.Path)
    args = parser.parse_args()
    radv = args.radv_output is not None

    source = args.work / "source"
    build = args.work / "build"
    copy_source(args.root, source, args.ports, radv)
    cross = args.work / "desktop-cross.ini"
    args.work.mkdir(parents=True, exist_ok=True)
    write_cross_file(cross, args.root, args.root_build, args.arch)

    options = [
        "-Dplatforms=[]",
        "-Dvulkan-drivers=virtio,amd" if radv else "-Dvulkan-drivers=virtio",
        "-Dgallium-drivers=[]",
        "-Dglx=disabled",
        "-Dopengl=false",
        "-Degl=disabled",
        "-Dgbm=disabled",
        "-Dllvm=disabled",
        "-Dbuild-tests=false",
        "-Dvideo-codecs=[]",
        "-Dshader-cache=disabled",
        "-Dzlib=disabled",
        "-Dzstd=disabled",
        "-Dexpat=disabled",
        "-Dxmlconfig=disabled",
    ]
    # Mesa takes the system for one with DRM, so it requires libdrm. It allows libdrm's
    # subproject only when asked, and Meson uses it only when forced to, since the wrap mode keeps
    # every other dependency from falling back. It is linked into the ICDs rather than installed:
    # nothing else on the system uses it.
    options += [
        "-Dallow-fallback-for=libdrm",
        "--force-fallback-for=libdrm",
        "-Dlibdrm:default_library=static",
    ]
    targets = ["src/virtio/vulkan/libvulkan_virtio.so"]
    if radv:
        options.append("-Damdgpu-virtio=true")
        targets.append("src/amd/vulkan/libvulkan_radeon.so")

    environment = dict(os.environ)
    environment["PATH"] = str(args.root / ".venv/bin") + ":/opt/homebrew/bin:/usr/bin:/bin"
    subprocess.run(
        [
            "meson",
            "setup",
            "--wipe",
            "--wrap-mode=nofallback",
            "--cross-file",
            str(args.root / f"cross/{args.arch}-elf.ini"),
            "--cross-file",
            str(cross),
            str(build),
            str(source),
            *options,
        ],
        check=True,
        env=environment,
    )
    subprocess.run(["ninja", "-C", str(build), *targets], check=True, env=environment)
    install(build / "src/virtio/vulkan/libvulkan_virtio.so", args.output, args.objcopy)
    write_manifest(args.manifest, "libvulkan_virtio.so")
    if radv:
        install(build / "src/amd/vulkan/libvulkan_radeon.so", args.radv_output, args.objcopy)
        write_manifest(args.radv_manifest, "libvulkan_radeon.so")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
