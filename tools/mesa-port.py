#!/usr/bin/env python3
"""Build the pinned Mesa drivers against the DesktopOS user runtime: the Venus Vulkan ICD on every
architecture, and on x86-64 the RADV and ANV Vulkan ICDs, radeonsi's VA-API driver, and the Intel
virtio layer Intel's media driver reaches the GPU through. Also collect the license notices of the
Mesa and libdrm sources they are linked from."""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import sysconfig
from typing import NamedTuple

import compilercache
import hosttools
import license_notices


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


def copy_source(
    root: pathlib.Path,
    destination: pathlib.Path,
    ports: pathlib.Path,
    radv: bool,
    anv: bool,
    honeykrisp: bool,
    libva_version_header: pathlib.Path | None,
) -> None:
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
    # The Venus renderer makes all host-visible memory exportable, and ANV gives exportable memory caching its GPU
    # does not snoop, whatever the memory's type (anv_AllocateMemory), while the renderer has the guest map a type that
    # is cached and coherent cached (vkr_device_memory_export_blob). Where ANV also has an uncached coherent type, a
    # cached one is given as not coherent, so that programs flush and invalidate it, which vn_renderer_desktop.c does.
    replace_once(
        vulkan / "vn_physical_device.c",
        "   if (!has_coherent_cached) {\n"
        "      props->memoryTypes[first_coherent].propertyFlags |=\n"
        "         VK_MEMORY_PROPERTY_HOST_CACHED_BIT;\n"
        "   }\n",
        "   if (!has_coherent_cached) {\n"
        "      props->memoryTypes[first_coherent].propertyFlags |=\n"
        "         VK_MEMORY_PROPERTY_HOST_CACHED_BIT;\n"
        "   }\n"
        "   if (physical_dev->renderer_driver_id ==\n"
        "       VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA) {\n"
        "      const VkMemoryPropertyFlags cached_coherent =\n"
        "         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |\n"
        "         VK_MEMORY_PROPERTY_HOST_CACHED_BIT;\n"
        "      bool has_coherent_uncached = false;\n"
        "      for (uint32_t i = 0; i < props->memoryTypeCount; i++) {\n"
        "         if ((props->memoryTypes[i].propertyFlags & cached_coherent) ==\n"
        "             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)\n"
        "            has_coherent_uncached = true;\n"
        "      }\n"
        "      for (uint32_t i = 0; has_coherent_uncached && i < props->memoryTypeCount;\n"
        "           i++) {\n"
        "         VkMemoryPropertyFlags *flags = &props->memoryTypes[i].propertyFlags;\n"
        "         if ((*flags & cached_coherent) == cached_coherent)\n"
        "            *flags &= ~VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;\n"
        "      }\n"
        "   }\n",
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
        "      memcpy((char *)ring->shared.buffer + offset, data, size);",
        "      memcpy((char *)ring->shared.buffer + offset, data, size);\n"
        "      desktop_gpu_mapping_writeback((char *)ring->shared.buffer + offset, size);",
    )
    replace_once(
        ring,
        "      memcpy((char *)ring->shared.buffer + offset, data, s);\n"
        "      memcpy(ring->shared.buffer, (const char *)data + s, size - s);",
        "      memcpy((char *)ring->shared.buffer + offset, data, s);\n"
        "      desktop_gpu_mapping_writeback((char *)ring->shared.buffer + offset, s);\n"
        "      memcpy(ring->shared.buffer, (const char *)data + s, size - s);\n"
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
    # Mesa's futex, which its simple_mtx and util_queue fences use in place of C11 mutexes and
    # condition variables, over DesktopOS's.
    shutil.copyfile(ports / "futex_desktop.cpp", destination / "src/util/futex_desktop.cpp")

    # VK_KHR_display over the display's GPU in place of Linux KMS. The file is replaced rather than
    # added, so the WSI's meson.build needs no change; the tree is hard-linked to the submodule, so
    # the link goes before the copy.
    display_wsi = destination / "src/vulkan/wsi/wsi_common_display.c"
    display_wsi.unlink()
    shutil.copyfile(ports / "wsi_display_desktop.c", display_wsi)
    replace_once(
        destination / "src/util/futex.h",
        "#elif defined(__OpenBSD__)\n#define UTIL_FUTEX_SUPPORTED 1",
        "#elif defined(__OpenBSD__)\n#define UTIL_FUTEX_SUPPORTED 1\n"
        "#elif defined(__managarm__)\n#define UTIL_FUTEX_SUPPORTED 1",
    )
    replace_once(
        destination / "src/util/futex.c",
        "#else\n#error UTIL_FUTEX_SUPPORTED is not implemented",
        "#elif defined(__managarm__)\n/* futex_desktop.cpp */\n#else\n#error UTIL_FUTEX_SUPPORTED is not implemented",
    )
    # Its own library, since DesktopOS's system headers need C++20 and Mesa builds C++17.
    replace_once(
        destination / "src/util/meson.build",
        "libmesa_util_links += libmesa_util_simd\n",
        "libmesa_util_links += libmesa_util_simd\n"
        "if host_machine.system() == 'managarm'\n"
        "  libmesa_util_links += static_library(\n"
        "    'mesa_util_futex',\n"
        "    'futex_desktop.cpp',\n"
        "    include_directories : [inc_util],\n"
        "    override_options : ['cpp_std=c++20'],\n"
        "    gnu_symbol_visibility : 'hidden',\n"
        "    build_by_default : false,\n"
        "  )\n"
        "endif\n",
    )
    patch_window_wsi(destination, ports)
    patch_libdrm(root, destination)
    link_venus_protocol(root, destination)
    if radv or honeykrisp:
        patch_vdrm(destination, ports)
    if anv or honeykrisp:
        patch_image_modifiers(destination)
    if radv:
        patch_radv(root, destination, ports)
        patch_radeonsi(root, destination, ports, libva_version_header)
    if anv:
        patch_anv(destination, ports)
    if honeykrisp:
        patch_honeykrisp(destination, ports)


def patch_window_wsi(destination: pathlib.Path, ports: pathlib.Path) -> None:
    """VK_DESKTOP_window_surface, DesktopOS's own platform: declared in the registry Mesa generates
    its entry points and extension tables from, with its types from <vulkan/vulkan_desktop.h>, and
    served by wsi_window_desktop.c."""
    registry = destination / "src/vulkan/registry/vk.xml"
    replace_once(
        registry,
        '        <tag name="QNX"',
        '        <tag name="DESKTOP" author="DesktopOS" contact="Andrew Harper" />\n        <tag name="QNX"',
    )
    ohos = '        <platform name="ohos" protect="VK_USE_PLATFORM_OHOS" comment="Open Harmony OS" />'
    replace_once(
        registry,
        ohos,
        ohos + '\n        <platform name="desktop" protect="VK_USE_PLATFORM_DESKTOP" comment="DesktopOS windows" />',
    )
    qnx_flags = (
        '        <type category="bitmask">typedef <type>VkFlags</type> '
        "<name>VkScreenSurfaceCreateFlagsQNX</name>;</type>"
    )
    replace_once(
        registry,
        qnx_flags,
        qnx_flags + "\n"
        '        <type category="bitmask">typedef <type>VkFlags</type> '
        "<name>VkWindowSurfaceCreateFlagsDESKTOP</name>;</type>",
    )
    qnx_struct = '        <type category="struct" name="VkScreenSurfaceCreateInfoQNX">'
    replace_once(
        registry,
        qnx_struct,
        '        <type category="struct" name="VkWindowSurfaceCreateInfoDESKTOP">\n'
        '            <member values="VK_STRUCTURE_TYPE_WINDOW_SURFACE_CREATE_INFO_DESKTOP">'
        "<type>VkStructureType</type> <name>sType</name></member>\n"
        '            <member optional="true">const <type>void</type>* <name>pNext</name></member>\n'
        '            <member optional="true"><type>VkWindowSurfaceCreateFlagsDESKTOP</type> '
        "<name>flags</name></member>\n"
        '            <member noautovalidity="true"><type>uint64_t</type> <name>window</name></member>\n'
        "        </type>\n" + qnx_struct,
    )
    qnx_command = (
        '        <command successcodes="VK_SUCCESS" errorcodes="VK_ERROR_OUT_OF_HOST_MEMORY,'
        'VK_ERROR_OUT_OF_DEVICE_MEMORY,VK_ERROR_UNKNOWN,VK_ERROR_VALIDATION_FAILED">\n'
        "            <proto><type>VkResult</type> <name>vkCreateScreenSurfaceQNX</name></proto>"
    )
    replace_once(
        registry,
        qnx_command,
        '        <command successcodes="VK_SUCCESS" '
        'errorcodes="VK_ERROR_OUT_OF_HOST_MEMORY,VK_ERROR_INITIALIZATION_FAILED">\n'
        "            <proto><type>VkResult</type> <name>vkCreateWindowSurfaceDESKTOP</name></proto>\n"
        "            <param><type>VkInstance</type> <name>instance</name></param>\n"
        "            <param>const <type>VkWindowSurfaceCreateInfoDESKTOP</type>* <name>pCreateInfo</name></param>\n"
        '            <param optional="true">const <type>VkAllocationCallbacks</type>* '
        "<name>pAllocator</name></param>\n"
        "            <param><type>VkSurfaceKHR</type>* <name>pSurface</name></param>\n"
        "        </command>\n" + qnx_command,
    )
    replace_once(
        registry,
        "    </extensions>",
        '        <extension name="VK_DESKTOP_window_surface" number="1000" type="instance" '
        'depends="VK_KHR_surface" platform="desktop" author="DESKTOP" contact="Andrew Harper" '
        'supported="vulkan" nofeatures="true">\n'
        "            <require>\n"
        '                <enum value="1" name="VK_DESKTOP_WINDOW_SURFACE_SPEC_VERSION" />\n'
        '                <enum value="&quot;VK_DESKTOP_window_surface&quot;" '
        'name="VK_DESKTOP_WINDOW_SURFACE_EXTENSION_NAME" />\n'
        '                <enum offset="0" extends="VkStructureType" '
        'name="VK_STRUCTURE_TYPE_WINDOW_SURFACE_CREATE_INFO_DESKTOP" />\n'
        '                <type name="VkWindowSurfaceCreateFlagsDESKTOP" />\n'
        '                <type name="VkWindowSurfaceCreateInfoDESKTOP" />\n'
        '                <command name="vkCreateWindowSurfaceDESKTOP" />\n'
        "            </require>\n"
        "        </extension>\n"
        "    </extensions>",
    )

    # The platform's types are in a header of DesktopOS's rather than vulkan.h, given to everything
    # built with the platform's define, as generated code guarded by it may use them.
    replace_once(
        destination / "src/vulkan/meson.build",
        "if with_xlib_lease\n",
        "if host_machine.system() == 'managarm'\n"
        "  vulkan_wsi_list += ['-DVK_USE_PLATFORM_DESKTOP', '-include', 'vulkan/vulkan_desktop.h']\n"
        "endif\n"
        "if with_xlib_lease\n",
    )

    # The WSI keeps one interface per platform in an array indexed by platform, which must reach
    # DesktopOS's whatever the including file defines, so struct wsi_device is the same everywhere.
    wsi = destination / "src/vulkan/wsi"
    replace_once(
        wsi / "wsi_common.h",
        "#define VK_ICD_WSI_PLATFORM_MAX (VK_ICD_WSI_PLATFORM_METAL + 1)",
        "#include <vulkan/vk_icd_desktop.h>\n#define VK_ICD_WSI_PLATFORM_MAX (VK_ICD_WSI_PLATFORM_DESKTOP + 1)",
    )
    replace_once(
        wsi / "wsi_common_private.h",
        "VkResult wsi_headless_init_wsi(struct wsi_device *wsi_device,",
        "VkResult wsi_window_init_wsi(struct wsi_device *wsi_device,\n"
        "                             const VkAllocationCallbacks *alloc);\n"
        "void wsi_window_finish_wsi(struct wsi_device *wsi_device,\n"
        "                           const VkAllocationCallbacks *alloc);\n"
        "void wsi_window_surface_destroy(VkIcdSurfaceBase *icd_surface, VkInstance _instance,\n"
        "                                const VkAllocationCallbacks *pAllocator);\n\n"
        "VkResult wsi_headless_init_wsi(struct wsi_device *wsi_device,",
    )
    common = wsi / "wsi_common.c"
    replace_once(
        common,
        "#ifdef VK_USE_PLATFORM_METAL_EXT\n   result = wsi_metal_init_wsi(wsi, alloc, pdevice);",
        "#ifdef VK_USE_PLATFORM_DESKTOP\n   result = wsi_window_init_wsi(wsi, alloc);\n"
        "   if (result != VK_SUCCESS)\n      goto fail;\n#endif\n\n"
        "#ifdef VK_USE_PLATFORM_METAL_EXT\n   result = wsi_metal_init_wsi(wsi, alloc, pdevice);",
    )
    replace_once(
        common,
        "#ifdef VK_USE_PLATFORM_DISPLAY_KHR\n   wsi_display_finish_wsi(wsi, alloc);\n#endif",
        "#ifdef VK_USE_PLATFORM_DISPLAY_KHR\n   wsi_display_finish_wsi(wsi, alloc);\n#endif\n"
        "#ifdef VK_USE_PLATFORM_DESKTOP\n   wsi_window_finish_wsi(wsi, alloc);\n#endif",
    )
    replace_once(
        common,
        "#ifdef VK_USE_PLATFORM_WIN32_KHR\n   if (surface->platform == VK_ICD_WSI_PLATFORM_WIN32) {",
        "#ifdef VK_USE_PLATFORM_DESKTOP\n   if (surface->platform == VK_ICD_WSI_PLATFORM_DESKTOP) {\n"
        "      wsi_window_surface_destroy(surface, _instance, pAllocator);\n      return;\n   }\n#endif\n"
        "#ifdef VK_USE_PLATFORM_WIN32_KHR\n   if (surface->platform == VK_ICD_WSI_PLATFORM_WIN32) {",
    )
    shutil.copyfile(ports / "wsi_window_desktop.c", wsi / "wsi_window_desktop.c")
    replace_once(
        wsi / "meson.build",
        "if with_platform_macos\n  files_vulkan_wsi += files('wsi_common_metal.c'",
        "if host_machine.system() == 'managarm'\n  files_vulkan_wsi += files('wsi_window_desktop.c')\nendif\n\n"
        "if with_platform_macos\n  files_vulkan_wsi += files('wsi_common_metal.c'",
    )
    # Nothing here waits for a buffer implicitly, so an acquired image's semaphore and fence are
    # signaled with a dummy sync. Waiting for several syncs takes them all to be of a device's one
    # sync type, when it has one, without looking, which a dummy is not: a submission waiting for an
    # acquired image and for anything else, such as a sync file ANGLE imported, would hand the dummy
    # to the syncobj's wait. Every wait's type is checked.
    replace_once(
        destination / "src/vulkan/runtime/vk_sync.c",
        "   /* If we only have one sync type, there's no need to check everything */\n"
        "   if (device->physical->supported_sync_types[1] == NULL) {\n"
        "      assert(waits[0].sync->type == device->physical->supported_sync_types[0]);\n"
        "      return true;\n"
        "   }\n\n",
        "",
    )


def link_venus_protocol(root: pathlib.Path, destination: pathlib.Path) -> None:
    # The Venus driver is compiled against headers generated from the Venus protocol, which Mesa
    # takes from a subproject its wrap names, and this from the pinned submodule. The headers'
    # banner names the commit of the submodule rather than of the repository the copy is in.
    replace_once(
        destination / "subprojects/venus-protocol.wrap",
        "directory = venus-protocol-1.1.3",
        "directory = venus-protocol",
    )
    protocol = destination / "subprojects/venus-protocol"
    link_tree(root / "external/venus-protocol", protocol)
    replace_once(
        protocol / "meson.build",
        "command: ['git', 'rev-parse', '--short=8', 'HEAD'],",
        f"command: ['git', '-C', '{root / 'external/venus-protocol'}', 'rev-parse', '--short=8', 'HEAD'],",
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
    # libdrm_amdgpu's handle table shares a function's name with gallium's util/u_handle_table.c.
    # Linux keeps them apart by making libdrm_amdgpu a shared library; linked statically into
    # radeonsi's VA driver beside gallium, they collide, so libdrm's are renamed.
    replace_once(
        destination / "subprojects/libdrm/amdgpu/handle_table.h",
        '#include "libdrm_macros.h"\n',
        '#include "libdrm_macros.h"\n\n'
        "#define handle_table_insert amdgpu_handle_table_insert\n"
        "#define handle_table_remove amdgpu_handle_table_remove\n"
        "#define handle_table_lookup amdgpu_handle_table_lookup\n"
        "#define handle_table_fini amdgpu_handle_table_fini\n",
    )
    # With libdrm present, the WSI builds its DRM support, whose dma-buf header takes managarm for
    # Linux and wants Linux's uapi headers; it gets the portable definitions drm.h uses instead.
    replace_once(
        destination / "include/drm-uapi/dma-buf.h",
        "#if defined(__linux__) || defined(__managarm__)\n\n#include <linux/types.h>",
        "#if defined(__linux__)\n\n#include <linux/types.h>",
    )


def patch_vdrm(destination: pathlib.Path, ports: pathlib.Path) -> None:
    """vdrm, which Mesa's native contexts submit through, over libgpu. See ports/mesa/README.md#radv."""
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
    # A blob's mapping is libgpu's, in its own region of the address space, so it is undone
    # through vdrm rather than munmap.
    replace_once(
        vdrm / "vdrm.h",
        "static inline int\nvdrm_bo_export_dmabuf(",
        "int vdrm_bo_unmap(struct vdrm_device *vdev, uint32_t handle);\n\nstatic inline int\nvdrm_bo_export_dmabuf(",
    )
    # An imported blob's size comes from its driver: the descriptor standing for it is a channel,
    # which has no end to seek to.
    replace_once(
        vdrm / "vdrm.h",
        "int vdrm_bo_unmap(struct vdrm_device *vdev, uint32_t handle);",
        "int vdrm_bo_unmap(struct vdrm_device *vdev, uint32_t handle);\n"
        "int64_t vdrm_bo_size(struct vdrm_device *vdev, uint32_t handle);",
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

    vdrm = destination / "src/virtio/vdrm"
    replace_once(
        destination / "src/amd/common/virtio/amdgpu_virtio_device.c",
        "   *p = vdrm_vpipe_get_sync(dev->vdev);",
        "   *p = vdrm_desktop_get_sync(dev->vdev);",
    )
    # amdgpu_virtio gives every open in a process the device already open, as libdrm does for one
    # file descriptor, and with no descriptor any device matches. Once the driver has reported that
    # device's context lost (async_error), every context on it reports a reset, so a Vulkan device
    # made afterwards, as the compositor makes to compose on the GPU again after a GPU reset, would
    # be lost from the start. Such a device is passed over, and the open connects anew.
    replace_once(
        destination / "src/amd/common/virtio/amdgpu_virtio_device.c",
        "   for (dev = dev_list; dev; dev = dev->next)\n      if (fd_compare(dev->fd, fd) == 0)\n         break;",
        "   for (dev = dev_list; dev; dev = dev->next)\n      if (fd_compare(dev->fd, fd) == 0 &&\n"
        "          !p_atomic_read(&to_amdvgpu_shmem(dev->vdev->shmem)->async_error))\n         break;",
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
    replace_once(
        bo,
        "   off_t size = lseek(handle, 0, SEEK_END);\n   if (size == (off_t) -1) {\n"
        "      simple_mtx_unlock(&dev->handle_to_vbo_mutex);\n"
        '      mesa_loge("lseek failed (%s)\\n", strerror(errno));\n      return -1;\n   }\n'
        "   lseek(handle, 0, SEEK_CUR);",
        "   int64_t size = vdrm_bo_size(dev->vdev, kms_handle);\n   if (size < 0) {\n"
        "      simple_mtx_unlock(&dev->handle_to_vbo_mutex);\n      return -1;\n   }",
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
    # RADV presents into windows; Venus cannot share memory with the compositor, so it does not.
    replace_once(
        radv / "radv_instance.c",
        "#ifndef VK_USE_PLATFORM_WIN32_KHR\n   .EXT_headless_surface = true,\n#endif\n};",
        "#ifndef VK_USE_PLATFORM_WIN32_KHR\n   .EXT_headless_surface = true,\n#endif\n"
        "#ifdef VK_USE_PLATFORM_DESKTOP\n   .DESKTOP_window_surface = true,\n#endif\n};",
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
        "   drmFreeVersion(version);\n\n   if (RADV_DEBUG(instance, STARTUP))",
        "   drmFreeVersion(version);\n#endif\n\n   if (RADV_DEBUG(instance, STARTUP))",
    )
    # With VK_KHR_display enabled, RADV opens the device's primary node as the KMS master for the
    # display WSI. radv_desktop.c's device has no nodes at all, and wsi_display_desktop.c reaches the
    # display through libgpu rather than a file descriptor, so there is nothing to open.
    replace_once(
        physical,
        "   if (instance->vk.enabled_extensions.KHR_display) {\n"
        "      pdev->wsi_master_fd = open(drm_device->nodes[DRM_NODE_PRIMARY], O_RDWR | O_CLOEXEC);",
        "   if (instance->vk.enabled_extensions.KHR_display &&\n"
        "       (drm_device->available_nodes & (1 << DRM_NODE_PRIMARY))) {\n"
        "      pdev->wsi_master_fd = open(drm_device->nodes[DRM_NODE_PRIMARY], O_RDWR | O_CLOEXEC);",
    )


def patch_radeonsi(
    root: pathlib.Path, destination: pathlib.Path, ports: pathlib.Path, libva_version_header: pathlib.Path
) -> None:
    """radeonsi's VA-API driver, over the same native context as RADV. See drivers/video.md."""
    # Mesa compiles its VA frontend against libva's headers, which the system's libva.so is built
    # from: the submodule's, with the version header ports/libva generates, as a subproject that
    # provides them alone.
    replace_once(destination / "subprojects/libva.wrap", "directory = libva-2.24.1", "directory = libva")
    libva = destination / "subprojects/libva"
    link_tree(root / "external/libva/va", libva / "va")
    shutil.copyfile(libva_version_header, libva / "va/va_version.h")
    version = re.search(r'#define VA_VERSION_S\s+"([0-9.]+)"', libva_version_header.read_text())
    if not version:
        raise SystemExit(f"No VA_VERSION_S in {libva_version_header}")
    (libva / "meson.build").write_text(
        f"project('libva', 'c', version : '{version.group(1)}')\n"
        "libva_dep = declare_dependency(include_directories : include_directories('.'),\n"
        f"                               version : '{version.group(1)}')\n"
    )

    # radeonsi's shader linker reads the ELF objects LLVM compiles shaders to, with libelf. Built
    # without LLVM, ACO compiles every shader to a raw binary, so the linker is given stubs that
    # refuse an ELF object, and libelf is not needed. See ac_rtld_none.c.
    replace_once(
        destination / "meson.build",
        "elif with_gallium_radeonsi and with_gfx_compute\n  error('Gallium driver radeonsi requires libelf')",
        "elif with_gallium_radeonsi and with_gfx_compute and amd_with_llvm\n"
        "  error('Gallium driver radeonsi requires libelf')",
    )
    common = destination / "src/amd/common"
    shutil.copyfile(ports / "ac_rtld_none.c", common / "ac_rtld_none.c")
    replace_once(
        common / "meson.build",
        "if dep_elf.found()\n  amd_common_files += files(\n    'ac_rtld.c',",
        "if not dep_elf.found() and with_gallium_radeonsi\n  amd_common_files += files('ac_rtld_none.c')\nendif\n"
        "if dep_elf.found()\n  amd_common_files += files(\n    'ac_rtld.c',",
    )

    # There are no DRM nodes, so the GPU has no descriptor: -1 stands for the one libgpu reaches
    # through the amdgpu native context, as it does for RADV. The pipe loader takes it for
    # radeonsi's, and radeonsi reaches it through amdgpu_virtio as it does on Linux for
    # AMD_FORCE_VPIPE.
    loader = destination / "src/gallium/auxiliary/pipe-loader/pipe_loader_drm.c"
    replace_once(
        loader,
        "   if (fd < 0 || (new_fd = os_dupfd_cloexec(fd)) < 0)\n     return false;",
        "#ifdef __managarm__\n   if (fd < 0)\n      return pipe_loader_drm_probe_fd_nodup(dev, fd, zink);\n#endif\n"
        "   if (fd < 0 || (new_fd = os_dupfd_cloexec(fd)) < 0)\n     return false;",
    )
    # Its PCI identity would be read from the descriptor's DRM device, which -1 has none of, so the
    # probe could only fail, and log "failed to retrieve device information" for every VA display.
    # The device stays a platform one, as that failure leaves it.
    replace_once(
        loader,
        "   if (loader_get_pci_id_for_fd(fd, &vendor_id, &chip_id)) {",
        "#ifdef __managarm__\n   if (fd >= 0 && loader_get_pci_id_for_fd(fd, &vendor_id, &chip_id)) {\n#else\n"
        "   if (loader_get_pci_id_for_fd(fd, &vendor_id, &chip_id)) {\n#endif",
    )
    replace_once(
        loader,
        '   if (zink)\n      ddev->base.driver_name = strdup("zink");\n   else\n'
        "      ddev->base.driver_name = loader_get_driver_for_fd(fd);",
        '   if (zink)\n      ddev->base.driver_name = strdup("zink");\n#ifdef __managarm__\n'
        '   else if (fd < 0)\n      ddev->base.driver_name = strdup("radeonsi");\n#endif\n   else\n'
        "      ddev->base.driver_name = loader_get_driver_for_fd(fd);",
    )
    si_pipe = destination / "src/gallium/drivers/radeonsi/si_pipe.c"
    replace_once(
        si_pipe,
        "   version = drmGetVersion(fd);\n   if (!version)\n     return NULL;",
        "#ifdef __managarm__\n   version = fd < 0 ? NULL : drmGetVersion(fd);\n   if (!version && fd >= 0)\n"
        "     return NULL;\n#else\n"
        "   version = drmGetVersion(fd);\n   if (!version)\n     return NULL;\n#endif",
    )
    replace_once(
        si_pipe,
        '#ifdef HAVE_AMDGPU_VIRTIO\n   if (strcmp(version->name, "virtio_gpu") == 0) {',
        "#ifdef HAVE_AMDGPU_VIRTIO\n#ifdef __managarm__\n   if (fd < 0) {\n      options.is_virtio = true;\n"
        "      rw = amdgpu_winsys_create(-1, config, radeonsi_screen_create_impl, debug_flags, &options);\n"
        "   } else\n#endif\n"
        '   if (strcmp(version->name, "virtio_gpu") == 0) {',
    )

    # The VA frontend makes its screen for the display vaGetDisplayDesktop gives.
    context = destination / "src/gallium/frontends/va/context.c"
    replace_once(
        context,
        "#include <va/va_drmcommon.h>",
        '#include <va/va_drmcommon.h>\n#ifdef __managarm__\n#include <va/va_desktop.h>\n#include "util/log.h"\n#endif',
    )
    # Upstream answers each way initialization can fail with the same status, and says nothing, so
    # the port says which it was. radeonsi offers no video when the GPU reports no video ring, as
    # the amdgpu driver does when its video engine failed to start.
    replace_once(
        context,
        "   if (!drv->vscreen)\n      goto error_screen;\n\n"
        "   /* video cannot work if these are not supported */\n"
        "   if (!drv->vscreen->pscreen->get_video_param || "
        "!drv->vscreen->pscreen->is_video_format_supported)\n      goto error_pipe;",
        "   if (!drv->vscreen) {\n#ifdef __managarm__\n"
        '      mesa_loge("va: no screen: the driver could not reach the GPU");\n#endif\n'
        "      goto error_screen;\n   }\n\n"
        "   /* video cannot work if these are not supported */\n"
        "   if (!drv->vscreen->pscreen->get_video_param || "
        "!drv->vscreen->pscreen->is_video_format_supported) {\n#ifdef __managarm__\n"
        '      mesa_loge("va: the GPU reports no video engine");\n#endif\n'
        "      goto error_pipe;\n   }",
    )
    replace_once(
        context,
        "   drv->pipe = pipe_create_multimedia_context(drv->vscreen->pscreen, compute_only);\n"
        "   if (!drv->pipe)\n      goto error_pipe;",
        "   drv->pipe = pipe_create_multimedia_context(drv->vscreen->pscreen, compute_only);\n"
        "   if (!drv->pipe) {\n#ifdef __managarm__\n"
        '      mesa_loge("va: the driver could not create a context on the GPU");\n#endif\n'
        "      goto error_pipe;\n   }",
    )
    replace_once(
        context,
        "   case VA_DISPLAY_ANDROID:\n      FREE(drv);\n      return VA_STATUS_ERROR_UNIMPLEMENTED;",
        "#ifdef __managarm__\n   case VA_DISPLAY_DESKTOP:\n"
        "      drv->vscreen = vl_drm_screen_create(-1, false);\n      break;\n#endif\n"
        "   case VA_DISPLAY_ANDROID:\n      FREE(drv);\n      return VA_STATUS_ERROR_UNIMPLEMENTED;",
    )


def patch_image_modifiers(destination: pathlib.Path) -> None:
    """The Vulkan runtime keeps an image's DRM format modifier on Linux and the BSDs alone, and ANV and
    Honeykrisp read it everywhere."""
    runtime = destination / "src/vulkan/runtime"
    for path, count in ((runtime / "vk_image.h", 1), (runtime / "vk_image.c", 3)):
        text = path.read_text()
        guard = "#if DETECT_OS_LINUX || DETECT_OS_BSD\n"
        if text.count(guard) != count:
            raise SystemExit(f"{path}: expected {count} of {guard!r}")
        path.unlink()
        path.write_text(text.replace(guard, "#if DETECT_OS_LINUX || DETECT_OS_BSD || DETECT_OS_MANAGARM\n"))


def patch_anv(destination: pathlib.Path, ports: pathlib.Path) -> None:
    """ANV over the Intel GPU driver's xe native context, through Mesa's Intel virtio layer and the
    vdrm transport patch_radv replaces. See ports/mesa/README.md#anv."""
    virtio = destination / "src/intel/dev/virtio"
    shutil.copyfile(ports / "xe_virtio_desktop.c", virtio / "xe_virtio_desktop.c")
    replace_once(
        destination / "src/intel/dev/meson.build",
        "  'virtio/i915_virtio_ccmd_execbuf.c',\n)",
        "  'virtio/i915_virtio_ccmd_execbuf.c',\n  'virtio/xe_virtio_desktop.c',\n)",
    )
    private = virtio / "intel_virtio_priv.h"
    replace_once(
        private,
        "   uint32_t next_blob_id;\n   uint32_t refcnt;\n\n   bool vpipe;\n",
        "   uint32_t next_blob_id;\n   uint32_t refcnt;\n\n   bool vpipe;\n\n"
        "   /* The descriptor the device was opened with, which fds are matched against: on DesktopOS\n"
        "    * no two descriptors are known to share a description. */\n"
        "   int client_fd;\n\n"
        "   /* Whether the context speaks the xe native context, and each exec queue's timeline. */\n"
        "   bool is_xe;\n"
        "   /* The PAT index compressed memory is bound with, or 0 where none may be. */\n"
        "   uint32_t xe_compressed_pat;\n"
        "   uint32_t *xe_timelines;\n"
        "   uint32_t xe_timeline_count;\n",
    )
    replace_once(
        private,
        "int i915_virtio_gem_execbuffer2(",
        "bool xe_virtio_connect(struct intel_virtio_device *dev, int fd);\n"
        "int xe_virtio_ioctl(struct intel_virtio_device *dev, unsigned long cmd, void *arg);\n\n"
        "int i915_virtio_gem_execbuffer2(",
    )
    replace_once(
        virtio / "intel_virtio.h",
        "struct util_sync_provider *intel_virtio_sync_provider(int fd);\n#else",
        "struct util_sync_provider *intel_virtio_sync_provider(int fd);\n"
        "bool intel_virtio_is_xe(int fd);\n"
        "uint32_t intel_virtio_xe_compressed_pat(int fd);\n"
        "int intel_virtio_bo_unmap(int fd, uint32_t handle);\n"
        "int64_t intel_virtio_bo_size(int fd, uint32_t handle);\n#else",
    )

    # Intel's media driver reaches the GPU through the same layer, built again on its own as
    # libintel_virtio.so, which exports the entry points its port calls and keeps the rest, Mesa's
    # utilities and vdrm among them, to itself. See ports/media-driver/README.md.
    (virtio / "intel_virtio.sym").write_text(
        "{\n  global:\n    intel_virtio_*;\n    is_intel_virtio_fd;\n  local:\n    *;\n};\n"
    )
    replace_once(
        destination / "src/intel/dev/meson.build",
        "idep_intel_dev = declare_dependency(",
        "if with_intel_virtio\n"
        "libintel_virtio = shared_library(\n"
        "  'intel_virtio',\n"
        "  files(\n"
        "    'virtio/intel_virtio_bo.c',\n"
        "    'virtio/intel_virtio_device.c',\n"
        "    'virtio/i915_virtio_ccmd.c',\n"
        "    'virtio/i915_virtio_ccmd_execbuf.c',\n"
        "    'virtio/xe_virtio_desktop.c',\n"
        "  ),\n"
        "  include_directories : [inc_include, inc_src, inc_intel, inc_intel_dev_virtio],\n"
        "  dependencies : [dep_libdrm, idep_mesautil, idep_intel_dev_wa, idep_intel_dev_info_gen],\n"
        "  link_with : [link_intel_dev_virtio],\n"
        "  link_args : ['-Wl,--version-script=' + meson.current_source_dir() / 'virtio/intel_virtio.sym'],\n"
        "  link_depends : files('virtio/intel_virtio.sym'),\n"
        ")\n"
        "endif\n\n"
        "idep_intel_dev = declare_dependency(",
    )
    # A syncobj and the sync files it imports and exports are the sync provider's: there is no DRM
    # node to ask. A syncobj has no descriptor of its own, which the provider refuses to make.
    commands = virtio / "i915_virtio_ccmd.c"
    replace_once(
        commands,
        "   if (args->flags)\n      assert(!dev->vpipe);\n\n"
        "   if (!dev->vpipe)\n      return intel_virtio_ioctl_errno(dev->fd, cmd, args);\n\n"
        "   int ret = dev->sync->fd_to_handle(dev->sync, args->fd, &args->handle);",
        "   int ret = (args->flags & DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE) ?\n"
        "      dev->sync->import_sync_file(dev->sync, args->handle, args->fd) :\n"
        "      dev->sync->fd_to_handle(dev->sync, args->fd, &args->handle);",
    )
    replace_once(
        commands,
        "   if (args->flags)\n      assert(!dev->vpipe);\n\n"
        "   if (!dev->vpipe)\n      return intel_virtio_ioctl_errno(dev->fd, cmd, args);\n\n"
        "   int ret = dev->sync->handle_to_fd(dev->sync, args->handle, &args->fd);",
        "   int ret = (args->flags & DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE) ?\n"
        "      dev->sync->export_sync_file(dev->sync, args->handle, &args->fd) :\n"
        "      dev->sync->handle_to_fd(dev->sync, args->handle, &args->fd);",
    )

    # Every descriptor the layer is given on DesktopOS stands for the GPU service, which is reached
    # through libgpu rather than a virtio-gpu node; the context is the xe native context's.
    device = virtio / "intel_virtio_device.c"
    replace_once(
        device,
        "      int err = os_same_file_description(itr->fd, fd);\n      if (!err) {",
        "      if (itr->client_fd == fd || !os_same_file_description(itr->fd, fd)) {",
    )
    replace_once(
        device,
        "   drmVersionPtr version = drmGetVersion(fd);\n"
        '   bool is_virtio = !strcmp(version->name, "virtio_gpu");\n'
        "   drmFreeVersion(version);",
        "   (void)fd;\n   bool is_virtio = true;",
    )
    replace_once(
        device,
        '   if (debug_get_bool_option("INTEL_VIRTIO_FORCE_VTEST", false)) {\n'
        "      dev->vdrm = vdrm_device_connect(-1, VIRTGPU_DRM_CONTEXT_I915);\n"
        "      dev->vpipe = true;\n"
        "   } else {\n"
        "      dev->vdrm = vdrm_device_connect(fd, VIRTGPU_DRM_CONTEXT_I915);\n"
        "   }\n\n"
        "   if (!dev->vdrm) {\n      free(dev);\n      return -EINVAL;\n   }\n\n"
        "   if (dev->vpipe)\n"
        "      dev->sync = vdrm_vpipe_get_sync(dev->vdrm);\n"
        "   else\n"
        "      dev->sync = util_sync_provider_drm(fd);",
        "   if (!xe_virtio_connect(dev, fd)) {\n      free(dev);\n      return -EINVAL;\n   }",
    )
    replace_once(
        device,
        "   dev->fd = os_dupfd_cloexec(fd);",
        "   dev->fd = os_dupfd_cloexec(fd);\n   dev->client_fd = fd;",
    )
    replace_once(
        device,
        "      vdrm_device_close(dev->vdrm);\n      close(dev->fd);\n",
        "      vdrm_device_close(dev->vdrm);\n      close(dev->fd);\n      free(dev->xe_timelines);\n",
    )
    # xe's ioctls share numbers with i915's, so a context speaking xe takes the driver's own, those
    # in DRM's driver range, before the i915 commands see them. DRM's own (syncobjs above the range,
    # prime and GEM_CLOSE below it) stay shared.
    replace_once(
        virtio / "i915_virtio_ccmd.c",
        "      return ioctl(fd, cmd, req);\n   }\n",
        "      return ioctl(fd, cmd, req);\n   }\n\n"
        "   if (dev->is_xe && _IOC_NR(cmd) >= DRM_COMMAND_BASE && _IOC_NR(cmd) < DRM_COMMAND_END) {\n"
        "      errno = xe_virtio_ioctl(dev, cmd, req);\n"
        "      goto out;\n"
        "   }\n",
    )
    replace_once(
        destination / "src/intel/dev/intel_kmd.c",
        "   enum intel_kmd_type type = INTEL_KMD_TYPE_INVALID;\n   drmVersionPtr version = drmGetVersion(fd);",
        "   enum intel_kmd_type type = INTEL_KMD_TYPE_INVALID;\n"
        "   if (is_intel_virtio_fd(fd))\n"
        "      return intel_virtio_is_xe(fd) ? INTEL_KMD_TYPE_XE : INTEL_KMD_TYPE_I915;\n"
        "   drmVersionPtr version = drmGetVersion(fd);",
    )

    # The driver maps every buffer write-back for the processor and accepts only the PAT indices the
    # GPU snoops through (drivers/intelgpu/README.md#page-tables), so every use takes the cached,
    # coherent index, and compressed memory the coherent compressed one the capset names in place of
    # the non-coherent ones Mesa's tables give. Where it names none, nothing is compressed
    # (INTEL_DEBUG=noccs), the debug variable read first so that reading it later keeps the bit.
    info = destination / "src/intel/dev/intel_device_info.c"
    replace_once(info, '#include "intel_hwconfig.h"\n', '#include "intel_debug.h"\n#include "intel_hwconfig.h"\n')
    replace_once(
        info,
        "      devinfo->is_virtio = true;\n",
        "      devinfo->is_virtio = true;\n"
        "      devinfo->pat.writecombining = devinfo->pat.cached_coherent;\n"
        "      devinfo->pat.writeback_incoherent = devinfo->pat.cached_coherent;\n"
        "      devinfo->pat.scanout = devinfo->pat.cached_coherent;\n"
        "      uint32_t compressed_pat = intel_virtio_xe_compressed_pat(fd);\n"
        "      if (compressed_pat) {\n"
        "         devinfo->pat.compressed.index = compressed_pat;\n"
        "         devinfo->pat.compressed_scanout.index = compressed_pat;\n"
        "      } else {\n"
        "         process_intel_debug_variable();\n"
        "         BITSET_SET(intel_debug, DEBUG_NO_CCS);\n"
        "      }\n",
    )

    # A buffer's mapping is libgpu's, of the whole buffer and counted (vdrm_desktop.c), so it is
    # neither trimmed nor undone with munmap, and cannot be placed where the application asks.
    vulkan = destination / "src/intel/vulkan"
    backend = vulkan / "xe/anv_kmd_backend.c"
    replace_once(
        backend,
        "   void *ptr = mmap(placed_addr, offset + size, PROT_READ | PROT_WRITE,\n"
        "                    (placed_addr != NULL ? MAP_FIXED : 0) | MAP_SHARED,\n"
        "                    device->fd, args.offset);",
        "   void *ptr = device->physical->info.is_virtio ?\n"
        "      intel_virtio_bo_mmap(device->fd, bo->gem_handle, offset + size, placed_addr) :\n"
        "      mmap(placed_addr, offset + size, PROT_READ | PROT_WRITE,\n"
        "           (placed_addr != NULL ? MAP_FIXED : 0) | MAP_SHARED,\n"
        "           device->fd, args.offset);",
    )
    replace_once(
        backend,
        "   if (offset != 0)\n      munmap(ptr, offset);",
        "   if (offset != 0 && !device->physical->info.is_virtio)\n      munmap(ptr, offset);",
    )
    allocator = vulkan / "anv_allocator.c"
    replace_once(
        allocator,
        "   if (replace) {\n      map = mmap(map, map_size, PROT_NONE,",
        "   if (device->physical->info.is_virtio) {\n"
        "      intel_virtio_bo_unmap(device->fd, real->gem_handle);\n"
        "      return VK_SUCCESS;\n"
        "   }\n\n"
        "   if (replace) {\n      map = mmap(map, map_size, PROT_NONE,",
    )
    # An imported buffer's size comes from the GPU service, as amdgpu's does: the descriptor
    # standing for it is a channel, which has no end to seek to.
    replace_once(
        allocator,
        "      off_t size = lseek(fd, 0, SEEK_END);\n",
        "      off_t size = device->physical->info.is_virtio ?\n"
        "                   intel_virtio_bo_size(device->fd, gem_handle) :\n"
        "                   lseek(fd, 0, SEEK_END);\n",
    )
    physical = vulkan / "anv_physical_device.c"
    replace_once(
        physical,
        "      .EXT_map_memory_placed                 = device->info.has_mmap_offset,",
        "      .EXT_map_memory_placed                 = device->info.has_mmap_offset &&\n"
        "                                               !device->info.is_virtio,",
    )

    # ANV finds its device through libgpu rather than DRM nodes; see anv_desktop.c.
    shutil.copyfile(ports / "anv_desktop.c", vulkan / "anv_desktop.c")
    replace_once(
        vulkan / "meson.build",
        "anv_deps += idep_intel_driver_ds_headers\n",
        "anv_deps += idep_intel_driver_ds_headers\nlibanv_files += files('anv_desktop.c')\n",
    )
    replace_once(
        vulkan / "anv_instance.c",
        "   instance->vk.physical_devices.try_create_for_drm = anv_physical_device_try_create;",
        "   instance->vk.physical_devices.enumerate = anv_desktop_enumerate;",
    )
    replace_once(
        vulkan / "anv_private.h",
        "VkResult anv_physical_device_try_create(struct vk_instance *vk_instance,",
        "VkResult anv_desktop_enumerate(struct vk_instance *vk_instance);\n"
        "int anv_desktop_open_node(void);\n\n"
        "VkResult anv_physical_device_try_create(struct vk_instance *vk_instance,",
    )
    # The physical device and each logical device open the render node, whose descriptor the
    # virtio layer takes to stand for the GPU service: one of the process's own, made without a
    # file.
    replace_once(
        physical,
        "   fd = open(path, O_RDWR | O_CLOEXEC);\n   if (fd < 0) {",
        "   fd = anv_desktop_open_node();\n   if (fd < 0) {",
    )
    replace_once(
        vulkan / "anv_device.c",
        "   device->fd = open(physical_device->path, O_RDWR | O_CLOEXEC);",
        "   device->fd = anv_desktop_open_node();",
    )
    # A view format ANV cannot use, which add_image_view_format already skips, makes an image's
    # compression check call isl with ISL_FORMAT_UNSUPPORTED, which isl asserts against; without
    # assertions it reads as not compressible. Chromium's GPU process lists one where compression is
    # offered.
    replace_once(
        vulkan / "anv_image.c",
        "                            aspect, vk_tiling);\n\n"
        "      if (!isl_formats_are_ccs_e_compatible(devinfo, format, view_format))",
        "                            aspect, vk_tiling);\n\n"
        "      if (view_format == ISL_FORMAT_UNSUPPORTED)\n"
        "         return false;\n\n"
        "      if (!isl_formats_are_ccs_e_compatible(devinfo, format, view_format))",
    )
    # P010, the format 10-bit video decodes into, is sampled through a YCbCr conversion, as NV12 is
    # and as Chromium's GPU process samples a frame VA-API decoded. Upstream offers it only to
    # Vulkan Video; its planes are the R16 and R16G16 that 16-bit YCbCr formats sample, with the
    # conversion's range taken from its 10 bits.
    replace_once(
        vulkan / "anv_formats.c",
        "   ycbcr_fmt(VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16, 2, false, true,",
        "   ycbcr_fmt(VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16, 2, true, true,",
    )
    # From Xe2 compression is the memory's, by the PAT index it is bound with, and its metadata is
    # in flat CCS rather than in planes of the image, so a compressed modifier's planes are the
    # format's. An image of NV12 or P010 imported with one, as Chromium's GPU process imports a
    # frame Intel's media driver decoded (I915_FORMAT_MOD_4_TILED_LNL_CCS), is compressed plane by
    # plane as a single-plane image is, where ANV otherwise keeps multi-planar images uncompressed
    # for a sampler bug in the clear state Xe2's CCS no longer has.
    #
    # Nor does an image made with a compressed modifier on Xe2 give up its compression for the
    # views its flags allow. ANV binds memory dedicated to it compressed by the modifier alone, and
    # Xe2 decompresses whatever format a surface reads it in, so the image is compressed whatever
    # it says. Upstream turns compression off where a view's format might not support it, which
    # the modifier forbids, so it asserts (without assertions, fails the creation), relying on the
    # format query to have refused those flags. ANGLE queries a YCbCr import without
    # VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, then creates it with that flag and no format list. The
    # query still refuses such flags with a compressed modifier. A view of such an image must be in
    # a format that supports compression, as the formats of NV12's and P010's planes do.
    replace_once(
        vulkan / "anv_formats.c",
        "      if (isl_drm_modifier_has_aux(isl_mod_info->modifier)) {\n         return false;\n      }\n",
        "      if (isl_drm_modifier_has_aux(isl_mod_info->modifier) && devinfo->ver < 20) {\n"
        "         return false;\n      }\n",
    )
    image = vulkan / "anv_image.c"
    replace_once(
        image,
        "   if (mod_has_aux) {\n      assert(image->n_planes == 1);\n",
        "   if (mod_has_aux) {\n      assert(image->n_planes == 1 || devinfo->ver >= 20);\n",
    )
    replace_once(
        image,
        "      if (image->n_planes != 1 ||\n"
        "          (image->vk.create_flags & VK_IMAGE_CREATE_2_DISJOINT_BIT_KHR)) {\n",
        "      const VkImageDrmFormatModifierExplicitCreateInfoEXT *explicit_mod_info =\n"
        "         vk_find_struct_const(pCreateInfo->pNext,\n"
        "                              IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT);\n"
        "      const bool xe2_compressed_mod =\n"
        "         device->info->ver >= 20 && explicit_mod_info &&\n"
        "         isl_drm_modifier_has_aux(explicit_mod_info->drmFormatModifier);\n"
        "      if ((image->n_planes != 1 ||\n"
        "           (image->vk.create_flags & VK_IMAGE_CREATE_2_DISJOINT_BIT_KHR)) &&\n"
        "          !xe2_compressed_mod) {\n",
    )
    replace_once(
        image,
        "      if (device->info->ver >= 12 &&\n          !anv_formats_ccs_e_compatible(device->physical,\n",
        "      if (device->info->ver >= 12 && !xe2_compressed_mod &&\n"
        "          !anv_formats_ccs_e_compatible(device->physical,\n",
    )
    # ANV presents into windows, as RADV does.
    replace_once(
        vulkan / "anv_instance.c",
        "#ifndef VK_USE_PLATFORM_WIN32_KHR\n   .EXT_headless_surface                     = true,\n#endif\n};",
        "#ifndef VK_USE_PLATFORM_WIN32_KHR\n   .EXT_headless_surface                     = true,\n#endif\n"
        "#ifdef VK_USE_PLATFORM_DESKTOP\n   .DESKTOP_window_surface                   = true,\n#endif\n};",
    )


def patch_honeykrisp(destination: pathlib.Path, ports: pathlib.Path) -> None:
    """Honeykrisp over the Apple GPU driver's native context, through Mesa's Asahi virtio layer and vdrm.
    See ports/mesa/README.md#honeykrisp."""
    library = destination / "src/asahi/lib"
    device = library / "agx_device.c"
    # The GPU is always the service's: there is no node to ask for a driver's name.
    replace_once(
        device,
        "      drmVersionPtr version = drmGetVersion(dev->fd);\n"
        "      if (!version) {\n"
        '         fprintf(stderr, "cannot get version: %s", strerror(errno));\n'
        "         return NULL;\n"
        "      }\n\n"
        '      if (!strcmp(version->name, "asahi")) {\n'
        "         dev->is_virtio = false;\n"
        "         dev->ops = agx_device_drm_ops;\n"
        '      } else if (!strcmp(version->name, "virtio_gpu")) {\n'
        "         dev->is_virtio = true;\n"
        "         if (!agx_virtio_open_device(dev)) {\n"
        "            fprintf(\n"
        "               stderr,\n"
        '               "Error opening virtio-gpu device for Asahi native context\\n");\n'
        "            return false;\n"
        "         }\n"
        "      } else {\n"
        "         return false;\n"
        "      }\n\n"
        "      drmFreeVersion(version);\n",
        "      dev->is_virtio = true;\n      if (!agx_virtio_open_device(dev))\n         return false;\n",
    )
    # A machine without this GPU is not an error.
    replace_once(
        library / "agx_device_virtio.c",
        '   if (!vdrm) {\n      fprintf(stderr, "could not connect vdrm\\n");\n      return false;\n   }',
        "   if (!vdrm)\n      return false;",
    )
    # The dump of a command stream, which is for debugging, takes __u64 for Linux's unsigned long long.
    replace_once(
        library / "meson.build",
        "libasahi_decode = static_library(\n"
        "  'asahi_decode',\n"
        "  [libasahi_decode_files, agx_pack],\n"
        "  dependencies : [dep_valgrind, idep_mesautil],\n"
        "  c_args : [no_override_init_args, '-Wno-c2x-extensions'],",
        "libasahi_decode = static_library(\n"
        "  'asahi_decode',\n"
        "  [libasahi_decode_files, agx_pack],\n"
        "  dependencies : [dep_valgrind, idep_mesautil],\n"
        "  c_args : [no_override_init_args, '-Wno-c2x-extensions', '-Wno-format'],",
    )
    # Buffers, their mappings and the descriptors standing for them are libgpu's, reached through vdrm.
    replace_once(
        device,
        "   if (bo->_map)\n      munmap(bo->_map, bo->size);",
        "   if (bo->_map)\n      vdrm_bo_unmap(dev->vdrm, handle);",
    )
    replace_once(
        device,
        "   struct drm_gem_close args = {.handle = handle};\n   drmIoctl(dev->fd, DRM_IOCTL_GEM_CLOSE, &args);",
        "   vdrm_bo_close(dev->vdrm, handle);",
    )
    replace_once(
        device,
        "   ret = drmPrimeFDToHandle(dev->fd, fd, &gem_handle);\n   if (ret) {",
        "   gem_handle = vdrm_dmabuf_to_handle(dev->vdrm, fd);\n   if (!gem_handle) {",
    )
    replace_once(
        device,
        "      bo->size = lseek(fd, 0, SEEK_END);",
        "      bo->size = vdrm_bo_size(dev->vdrm, gem_handle);",
    )
    replace_once(
        device,
        "   int ret = drmPrimeHandleToFD(dev->fd, bo->handle, DRM_CLOEXEC | DRM_RDWR,\n"
        "                                &bo->prime_fd);\n"
        "   assert(ret == 0);",
        "   bo->prime_fd = vdrm_bo_export_dmabuf(dev->vdrm, bo->handle);",
    )
    # Upstream leaves the connection open.
    replace_once(
        device,
        "   glsl_type_singleton_decref();\n\n   close(dev->fd);",
        "   glsl_type_singleton_decref();\n\n   vdrm_device_close(dev->vdrm);\n   close(dev->fd);",
    )

    # Honeykrisp finds its device through libgpu rather than DRM nodes; see hk_desktop.c.
    vulkan = destination / "src/asahi/vulkan"
    shutil.copyfile(ports / "hk_desktop.c", vulkan / "hk_desktop.c")
    replace_once(vulkan / "meson.build", "  'hk_descriptor_set.h',", "  'hk_desktop.c',\n  'hk_descriptor_set.h',")
    instance = vulkan / "hk_instance.c"
    replace_once(
        instance,
        "   instance->vk.physical_devices.try_create_for_drm =\n      hk_create_drm_physical_device;",
        "   instance->vk.physical_devices.enumerate = hk_desktop_enumerate;",
    )
    replace_once(
        instance,
        "#ifndef VK_USE_PLATFORM_WIN32_KHR\n   .EXT_headless_surface = true,\n#endif\n",
        "#ifndef VK_USE_PLATFORM_WIN32_KHR\n   .EXT_headless_surface = true,\n#endif\n"
        "#ifdef VK_USE_PLATFORM_DESKTOP\n   .DESKTOP_window_surface = true,\n#endif\n",
    )
    replace_once(
        vulkan / "hk_physical_device.h",
        "VkResult hk_create_drm_physical_device(struct vk_instance *vk_instance,",
        "VkResult hk_desktop_enumerate(struct vk_instance *vk_instance);\n"
        "int hk_desktop_open_node(void);\n\n"
        "VkResult hk_create_drm_physical_device(struct vk_instance *vk_instance,",
    )
    physical = vulkan / "hk_physical_device.c"
    replace_once(
        physical,
        "   int fd = open(path, O_RDWR | O_CLOEXEC);",
        "   int fd = hk_desktop_open_node();",
    )
    replace_once(
        physical,
        "   drmVersionPtr version = drmGetVersion(fd);\n"
        "   if (!version) {\n"
        "      result =\n"
        "         vk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,\n"
        '                   "failed to query kernel driver version for device %s", path);\n'
        "      goto fail_fd;\n"
        "   }\n\n"
        '   bool is_asahi = (strcmp(version->name, "asahi") == 0);\n'
        '   is_asahi |= strcmp(version->name, "virtio_gpu") == 0;\n'
        "   drmFreeVersion(version);\n\n"
        "   if (!is_asahi) {\n"
        "      /* Fail silently */\n"
        "      result = VK_ERROR_INCOMPATIBLE_DRIVER;\n"
        "      goto fail_fd;\n"
        "   }\n\n"
        "   struct stat st;\n"
        "   if (stat(drm_device->nodes[DRM_NODE_RENDER], &st)) {\n"
        "      result = vk_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,\n"
        '                         "fstat() failed on %s: %m",\n'
        "                         drm_device->nodes[DRM_NODE_RENDER]);\n"
        "      goto fail_fd;\n"
        "   }\n"
        "   const dev_t render_dev = st.st_rdev;\n",
        "   const dev_t render_dev = 0;\n",
    )
    # There is no node to name, and a mapping cannot be placed where the application asks.
    replace_once(physical, "      .EXT_physical_device_drm = true,\n", "")
    replace_once(physical, "      .EXT_map_memory_placed = true,\n", "")
    replace_once(
        physical,
        "      .memoryMapPlaced = true,\n      .memoryMapRangePlaced = false,\n      .memoryUnmapReserve = true,",
        "      .memoryMapPlaced = false,\n      .memoryMapRangePlaced = false,\n      .memoryUnmapReserve = false,",
    )
    replace_once(
        vulkan / "hk_device_memory.c",
        "         munmap(mem->bo->_map, mem->bo->size);",
        "         vdrm_bo_unmap(hk_device_from_handle(device)->dev.vdrm, mem->bo->handle);",
    )
    replace_once(
        vulkan / "hk_device_memory.c",
        '#include "hk_device_memory.h"\n',
        '#include "hk_device_memory.h"\n\n#include "vdrm.h"\n',
    )

    # A build with assertions disassembles every shader into /dev/null, which a program whose file view
    # holds no /dev, as Chromium's GPU process, cannot open.
    replace_once(
        destination / "src/asahi/compiler/agx_compile.c",
        "   bool selftest = !dump_shaders;",
        "   bool selftest = false;",
    )

    # An image's memory is mapped for copies the processor makes. Imported memory cannot be.
    replace_once(
        vulkan / "hk_image.c",
        "      plane->map = agx_bo_map(mem->bo) + *offset_B;",
        "      plane->map = mem->vk.import_handle_type ? NULL : agx_bo_map(mem->bo) + *offset_B;",
    )

    # Syncobjs are vdrm_desktop.c's, kept in the process, so what Honeykrisp asks DRM of them goes to
    # its provider.
    replace_once(
        physical,
        "   pdev->syncobj_sync_type = vk_drm_syncobj_get_type(fd);",
        "   struct util_sync_provider *sync = vdrm_desktop_get_sync(pdev->dev.vdrm);\n"
        "   pdev->syncobj_sync_type = vk_drm_syncobj_get_type_from_provider(sync);\n"
        "   sync->finalize(sync);",
    )
    replace_once(
        physical,
        '#include "vk_drm_syncobj.h"\n',
        '#include "vdrm.h"\n#include "vk_drm_syncobj.h"\n',
    )
    logical = vulkan / "hk_device.c"
    replace_once(
        logical,
        "   drmDevicePtr drm_device = NULL;\n"
        "   int ret = drmGetDeviceFromDevId(pdev->render_dev, 0, &drm_device);\n"
        "   if (ret != 0) {\n"
        "      result = vk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,\n"
        '                         "Failed to get DRM device: %m");\n'
        "      goto fail_init;\n"
        "   }\n\n"
        "   const char *path = drm_device->nodes[DRM_NODE_RENDER];\n"
        "   dev->dev.fd = open(path, O_RDWR | O_CLOEXEC);\n"
        "   if (dev->dev.fd < 0) {\n"
        "      drmFreeDevice(&drm_device);\n"
        "      result = vk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,\n"
        '                         "failed to open device %s", path);\n'
        "      goto fail_init;\n"
        "   }",
        "   dev->dev.fd = hk_desktop_open_node();\n"
        "   if (dev->dev.fd < 0) {\n"
        "      result = vk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,\n"
        '                         "Failed to make a descriptor: %m");\n'
        "      goto fail_init;\n"
        "   }",
    )
    replace_once(
        logical,
        "   bool succ = agx_open_device(NULL, &dev->dev);\n   drmFreeDevice(&drm_device);\n",
        "   bool succ = agx_open_device(NULL, &dev->dev);\n",
    )
    replace_once(
        logical,
        "   vk_device_set_drm_fd(&dev->vk, dev->dev.fd);",
        "   dev->vk.sync = vdrm_desktop_get_sync(dev->dev.vdrm);",
    )
    # What the driver could not do that had no answer, and work it could not finish, count in the memory
    # the two share, which upstream does not read.
    replace_once(
        logical,
        "   return vk_check_printf_status(&dev->vk, &dev->dev.printf);",
        "   const struct asahi_shmem *shared = (const struct asahi_shmem *)dev->dev.vdrm->shmem;\n"
        "   if (p_atomic_read(&shared->async_error))\n"
        '      return vk_device_set_lost(&dev->vk, "The GPU could not finish its work");\n'
        "   return vk_check_printf_status(&dev->vk, &dev->dev.printf);",
    )
    replace_once(
        logical,
        '#include "hk_device.h"\n',
        '#include "hk_device.h"\n\n#include "asahi_proto.h"\n#include "vdrm.h"\n',
    )
    queue = vulkan / "hk_queue.c"
    replace_once(
        queue,
        "   int fd = dev->dev.fd;\n",
        "   struct util_sync_provider *sync = dev->vk.sync;\n",
    )
    replace_once(
        queue,
        "      drmSyncobjTransfer(fd, queue->drm.syncobj, ++queue->drm.timeline_value,\n"
        "                         syncobj->syncobj, wait->wait_value, 0);",
        "      sync->transfer(sync, queue->drm.syncobj, ++queue->drm.timeline_value,\n"
        "                     syncobj->syncobj, wait->wait_value, 0);",
    )
    replace_once(
        queue,
        "      drmSyncobjTransfer(fd, syncobj->syncobj, signal->signal_value,\n"
        "                         queue->drm.syncobj, queue->drm.timeline_value, 0);",
        "      sync->transfer(sync, syncobj->syncobj, signal->signal_value,\n"
        "                     queue->drm.syncobj, queue->drm.timeline_value, 0);",
    )
    replace_once(
        queue,
        "      int err = drmSyncobjTimelineWait(\n         dev->dev.fd, &queue->drm.syncobj,",
        "      int err = dev->vk.sync->timeline_wait(\n         dev->vk.sync, &queue->drm.syncobj,",
    )
    replace_once(
        queue,
        "   if (drmSyncobjCreate(dev->dev.fd, 0, &queue->drm.syncobj)) {",
        "   if (dev->vk.sync->create(dev->vk.sync, 0, &queue->drm.syncobj)) {",
    )
    replace_once(
        queue,
        "   if (drmSyncobjTimelineSignal(dev->dev.fd, &queue->drm.syncobj,\n"
        "                                &initial_value, 1)) {",
        "   if (dev->vk.sync->timeline_signal(dev->vk.sync, &queue->drm.syncobj,\n"
        "                                     &initial_value, 1)) {",
    )
    replace_once(
        queue,
        "   drmSyncobjDestroy(dev->dev.fd, queue->drm.syncobj);",
        "   dev->vk.sync->destroy(dev->vk.sync, queue->drm.syncobj);",
    )


class HostPackages(NamedTuple):
    """Where the build machine's package manager put what Mesa's build runs and what its own tools link, and the
    commands that install the latter."""

    programs: list[str]
    llvm_config: pathlib.Path
    pkg_config: pathlib.Path
    install_llvm: str
    install_translator: str


def host_packages() -> HostPackages:
    """Homebrew's on a Mac, wherever `brew --prefix` says it installs. On Linux the distribution's, with the newest LLVM
    that has its development files, which are the ones the unversioned SPIRV-LLVM-Translator beside them was built
    with."""
    if sys.platform == "darwin":
        brew = hosttools.find("brew")
        if brew is None:
            raise SystemExit("mesa-port: Homebrew was not found, and Mesa's build takes its tools from it")
        prefix = subprocess.run([brew, "--prefix"], capture_output=True, text=True, check=True).stdout.strip()
        homebrew = pathlib.Path(prefix)
        return HostPackages(
            [str(homebrew / "bin")],
            homebrew / "opt/llvm/bin/llvm-config",
            homebrew / "lib/pkgconfig",
            hosttools.install("llvm"),
            hosttools.install("spirv-llvm-translator"),
        )

    # A version that is only partly installed, as the one clang itself comes from may be, has no headers.
    versions = [
        int(path.parts[3].removeprefix("llvm-")) for path in pathlib.Path("/usr/lib").glob("llvm-*/include/llvm")
    ]
    version = max(versions, default=22)
    return HostPackages(
        ["/usr/local/bin"],
        pathlib.Path(f"/usr/lib/llvm-{version}/bin/llvm-config"),
        pathlib.Path("/usr/lib", sysconfig.get_config_var("MULTIARCH") or ".", "pkgconfig"),
        hosttools.install(
            "", f"llvm-{version}-dev libclang-{version}-dev libclang-cpp{version}-dev libclc-{version}-dev"
        ),
        hosttools.install("", f"libllvmspirvlib-{version}-dev spirv-tools-dev"),
    )


def build_host_tools(
    root: pathlib.Path, work: pathlib.Path, environment: dict[str, str], packages: HostPackages, asahi: bool
) -> pathlib.Path:
    """Builds mesa_clc and vtn_bindgen2, which compile the drivers' internal OpenCL shaders, for the build machine
    against its LLVM and SPIRV-LLVM-Translator, from the unpatched submodule, and with `asahi` the compiler that
    makes Honeykrisp's into the GPU's code. Returns a native file naming them for the cross build."""
    llvm_config = packages.llvm_config
    for path, install_command in (
        (llvm_config, packages.install_llvm),
        (packages.pkg_config / "LLVMSPIRVLib.pc", packages.install_translator),
    ):
        if not path.exists():
            raise SystemExit(
                f"Mesa's tools need a package that is not installed ({path}).\nInstall it with:  {install_command}"
            )
    build = work / "host"
    native = work / "host-native.ini"
    native.write_text(compilercache.meson_binaries("cc", "c++") + f"llvm-config = '{llvm_config}'\n")
    host_environment = dict(environment)
    host_environment["PKG_CONFIG_PATH"] = str(packages.pkg_config)
    if not (build / "build.ninja").exists():
        shutil.rmtree(build, ignore_errors=True)
        subprocess.run(
            [
                "meson",
                "setup",
                "--native-file",
                str(native),
                str(build),
                str(root / "external/mesa"),
                "-Dplatforms=[]",
                "-Dvulkan-drivers=[]",
                "-Dgallium-drivers=[]",
                "-Dglx=disabled",
                "-Degl=disabled",
                "-Dgbm=disabled",
                "-Dopengl=false",
                "-Dllvm=enabled",
                "-Dmesa-clc=enabled",
                # Which is what builds mesa_clc and vtn_bindgen2 without a driver needing them.
                "-Dinstall-mesa-clc=true",
                *(["-Dtools=asahi"] if asahi else []),
                "-Dbuild-tests=false",
                "-Dzstd=disabled",
                "-Dexpat=disabled",
                "-Dxmlconfig=disabled",
                "-Dvalgrind=disabled",
                "-Dlibunwind=disabled",
                "-Dshader-cache=disabled",
            ],
            check=True,
            env=host_environment,
        )
    tools = {"mesa_clc": "src/compiler/clc/mesa_clc", "vtn_bindgen2": "src/compiler/spirv/vtn_bindgen2"}
    if asahi:
        tools["asahi_clc"] = "src/asahi/clc/asahi_clc"
    subprocess.run(["ninja", "-C", str(build), *tools.values()], check=True, env=host_environment)
    tools_file = work / "host-tools.ini"
    tools_file.write_text("[binaries]\n" + "".join(f"{name} = '{build / path}'\n" for name, path in tools.items()))
    return tools_file


def file_prefix_flags(root: pathlib.Path, work: pathlib.Path) -> list[str]:
    """meson.build's file_prefix_flags for a build that compiles in work/build from sources in work/source:
    __FILE__ names a Mesa source from Mesa's tree and anything else from the repository, and debug data names
    every file relative to the repository, as the rest of the system's do (building.md#file-names)."""
    source = work / "source"
    build = work / "build"
    return [
        f"-fmacro-prefix-map={source}/=",
        f"-fmacro-prefix-map={os.path.relpath(source, build)}/=",
        f"-fmacro-prefix-map={root}/=",
        f"-fdebug-prefix-map={root}/={os.path.relpath(root, build)}/",
        "-fdebug-compilation-dir=" + os.path.relpath(build, root),
    ]


def cross_flags(root: pathlib.Path, root_build: pathlib.Path, work: pathlib.Path, arch: str) -> list[str]:
    target = arch + "-unknown-desktopos"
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
        root / "external/mlibc/options/linux-epoll/include",
        root / "external/mlibc/options/linux-eventfd/include",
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
        "-nostdlibinc",
        "-fstack-protector-strong",
        "-funwind-tables",
        "-ffunction-sections",
        "-fdata-sections",
        "-D_LIBUNWIND_IS_NATIVE_ONLY",
        "-D__managarm__=1",
        "-D_GNU_SOURCE",
        *file_prefix_flags(root, work),
    ] + ["-I" + str(path) for path in paths]


def write_cross_file(
    path: pathlib.Path, root: pathlib.Path, root_build: pathlib.Path, work: pathlib.Path, arch: str
) -> None:
    flags = cross_flags(root, root_build, work, arch)
    toolchain_bin = root / "build/toolchain/install/bin"
    libraries = [
        root_build / "library/gpu/libgpu.so",
        root_build / "library/window/libwindow.so",
        root_build / "library/base-cpp/libbase-cpp.so",
        root_build / "library/cxx/libc++.so",
        root_build / "library/base/libbase.so",
        # Builtins the compiler calls on its own, such as __cpu_model for addrlib's
        # __builtin_cpu_supports.
        root_build / "library/compiler-rt/libclang_rt.builtins.a",
    ]
    # The libraries are named explicitly, so the driver's own are left out with -nostdlib. -shared
    # goes to the driver rather than the linker, which would otherwise be given a program's base.
    link_flags = [
        "--target=" + arch + "-unknown-desktopos",
        "-nostdlib",
        "-shared",
        "-Wl,-Bdynamic",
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
        "has_function_clock_gettime = true\n\n"
        # The toolchain's, as the architecture's cross file names them, through ccache: every build here starts from
        # nothing.
        + compilercache.meson_binaries(str(toolchain_bin / "clang"), str(toolchain_bin / "clang++"))
    )


def header_api_version(source: pathlib.Path) -> str:
    """The Vulkan version of Mesa's headers, which its drivers report, as an ICD manifest gives it."""
    header = (source / "include/vulkan/vulkan_core.h").read_text()
    complete = re.search(
        r"#define VK_HEADER_VERSION_COMPLETE VK_MAKE_API_VERSION\(0, (\d+), (\d+), VK_HEADER_VERSION\)", header
    )
    patch = re.search(r"#define VK_HEADER_VERSION (\d+)", header)
    if complete is None or patch is None:
        raise SystemExit("mesa-port.py: vulkan_core.h does not say its version")
    return f"{complete[1]}.{complete[2]}.{patch[1]}"


def write_manifest(path: pathlib.Path, library: str, api_version: str) -> None:
    path.write_text(
        json.dumps(
            {
                "file_format_version": "1.0.0",
                "ICD": {
                    "library_path": f"/Desktop/Libraries/{library}",
                    "api_version": api_version,
                },
            },
            indent=2,
        )
        + "\n"
    )


def write_notices(
    build: pathlib.Path, source: pathlib.Path, targets: list[str], mesa: pathlib.Path, libdrm: pathlib.Path
) -> None:
    """The license notices of the sources the ICDs are linked from, Mesa's and libdrm's apart.
    Neither project has a license file naming its copyright holders: each file carries its own."""
    listed = subprocess.run(
        ["ninja", "-C", str(build), "-t", "inputs", *targets], check=True, capture_output=True, text=True
    ).stdout.split()
    sources = [os.path.normpath(build / path) for path in listed if path.endswith((".c", ".cc", ".cpp", ".h", ".hpp"))]
    # Generated sources are in the build directory, beside the tree.
    sources = [path for path in sources if path.startswith((str(source) + os.sep, str(build) + os.sep))]
    drm = source / "subprojects/libdrm"
    # libva's headers, which the VA driver is compiled against, are under libva's own license, which
    # the system volume carries for libva.so.
    libva = source / "subprojects/libva"
    ours = [path for path in sources if not path.startswith((str(drm) + os.sep, str(libva) + os.sep))]
    theirs = [path for path in sources if path.startswith(str(drm) + os.sep)]
    mesa.write_text(license_notices.collect("Mesa", str(source), ours))
    libdrm.write_text(license_notices.collect("libdrm", str(drm), theirs))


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
    parser.add_argument("--notices", type=pathlib.Path, required=True, help="Mesa's license notices.")
    parser.add_argument("--libdrm-notices", type=pathlib.Path, required=True)
    # RADV and radeonsi's VA driver, built when these are given.
    parser.add_argument("--radv-output", type=pathlib.Path)
    parser.add_argument("--radv-manifest", type=pathlib.Path)
    parser.add_argument("--va-output", type=pathlib.Path)
    parser.add_argument("--libva-version-header", type=pathlib.Path)
    # ANV, built when these are given, over the vdrm transport RADV's patches bring.
    parser.add_argument("--anv-output", type=pathlib.Path)
    parser.add_argument("--anv-manifest", type=pathlib.Path)
    # The Intel virtio layer on its own, for Intel's media driver, built with ANV.
    parser.add_argument("--intel-virtio-output", type=pathlib.Path)
    # Honeykrisp, built when these are given.
    parser.add_argument("--honeykrisp-output", type=pathlib.Path)
    parser.add_argument("--honeykrisp-manifest", type=pathlib.Path)
    args = parser.parse_args()
    radv = args.radv_output is not None
    anv = args.anv_output is not None
    honeykrisp = args.honeykrisp_output is not None
    if radv and (args.va_output is None or args.libva_version_header is None):
        parser.error("RADV is built with radeonsi's VA driver, which needs --va-output and --libva-version-header")
    if anv and not radv:
        parser.error("ANV uses the vdrm transport RADV's patches bring, so it needs --radv-output")
    if anv and args.intel_virtio_output is None:
        parser.error("ANV is built with the Intel virtio layer's library, which needs --intel-virtio-output")

    source = args.work / "source"
    build = args.work / "build"
    copy_source(args.root, source, args.ports, radv, anv, honeykrisp, args.libva_version_header)
    cross = args.work / "desktop-cross.ini"
    args.work.mkdir(parents=True, exist_ok=True)
    write_cross_file(cross, args.root, args.root_build, args.work, args.arch)

    drivers = ["virtio", *(["amd"] if radv else []), *(["intel"] if anv else []), *(["asahi"] if honeykrisp else [])]
    options = [
        # Where the system keeps what the drivers read at run time, such as libdrm's amdgpu.ids
        # (meson.build installs it), rather than the prefix of the Meson that runs the build.
        "--prefix=/Desktop",
        "--datadir=Data",
        "-Dplatforms=[]",
        "-Dvulkan-drivers=" + ",".join(drivers),
        "-Dgallium-drivers=[]",
        "-Dglx=disabled",
        "-Dopengl=false",
        "-Degl=disabled",
        "-Dgbm=disabled",
        "-Dllvm=disabled",
        "-Dbuild-tests=false",
        "-Dvideo-codecs=" + ("all" if radv else "[]"),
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
    # libva's headers, which radeonsi's VA driver is compiled against, come from a subproject the
    # same way. The Venus protocol always does: Mesa falls back to it without asking.
    fallbacks = ["libdrm", "libva"] if radv else ["libdrm"]
    options += [
        "-Dallow-fallback-for=" + ",".join(fallbacks),
        "--force-fallback-for=" + ",".join([*fallbacks, "venus-protocol"]),
        "-Dlibdrm:default_library=static",
    ]
    targets = ["src/virtio/vulkan/libvulkan_virtio.so"]
    if radv:
        options.append("-Damdgpu-virtio=true")
        targets.append("src/amd/vulkan/libvulkan_radeon.so")
        # radeonsi, for its VA frontend alone. The codecs, for VA-API and Vulkan Video alike, are
        # all Mesa has, H.264, HEVC and VC-1 among them, as Chromium's port builds its proprietary
        # codecs. See drivers/video.md#codecs.
        options += ["-Dgallium-drivers=radeonsi", "-Dgallium-va=enabled"]
        targets.append("src/gallium/targets/va/libgallium_drv_video.so")

    environment = dict(os.environ)
    packages = host_packages()
    environment["PATH"] = os.pathsep.join([str(args.root / ".venv/bin"), *packages.programs, "/usr/bin", "/bin"])
    native = []
    if anv or honeykrisp:
        # Their internal shaders are OpenCL C, compiled at build time by tools built for this machine.
        native = ["--native-file", str(build_host_tools(args.root, args.work, environment, packages, honeykrisp))]
        options.append("-Dmesa-clc=system")
    if honeykrisp:
        options.append("-Dprecomp-compiler=system")
        targets.append("src/asahi/vulkan/libvulkan_asahi.so")
    if anv:
        # Ray tracing and the compiler for Gfx8 and older are left out.
        options += [
            "-Dintel-virtio-experimental=true",
            "-Dintel-rt=disabled",
            "-Dintel-elk=false",
        ]
        targets += ["src/intel/vulkan/libvulkan_intel.so", "src/intel/dev/libintel_virtio.so"]
    subprocess.run(
        [
            "meson",
            "setup",
            "--wipe",
            "--wrap-mode=nofallback",
            *native,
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
    api_version = header_api_version(source)
    write_manifest(args.manifest, "libvulkan_virtio.so", api_version)
    if radv:
        install(build / "src/amd/vulkan/libvulkan_radeon.so", args.radv_output, args.objcopy)
        write_manifest(args.radv_manifest, "libvulkan_radeon.so", api_version)
        # libva names a driver <name>_drv_video.so; the library serves radeonsi alone.
        install(build / "src/gallium/targets/va/libgallium_drv_video.so", args.va_output, args.objcopy)
    if anv:
        install(build / "src/intel/vulkan/libvulkan_intel.so", args.anv_output, args.objcopy)
        write_manifest(args.anv_manifest, "libvulkan_intel.so", api_version)
        install(build / "src/intel/dev/libintel_virtio.so", args.intel_virtio_output, args.objcopy)
    if honeykrisp:
        install(build / "src/asahi/vulkan/libvulkan_asahi.so", args.honeykrisp_output, args.objcopy)
        write_manifest(args.honeykrisp_manifest, "libvulkan_asahi.so", api_version)
    write_notices(build, source, targets, args.notices, args.libdrm_notices)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
