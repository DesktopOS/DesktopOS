#!/usr/bin/env python3
"""Build the pinned Mesa Venus ICD against the DesktopOS user runtime."""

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


def copy_source(source: pathlib.Path, destination: pathlib.Path, backend: pathlib.Path) -> None:
    shutil.rmtree(destination, ignore_errors=True)
    shutil.copytree(
        source,
        destination,
        copy_function=os.link,
        ignore=shutil.ignore_patterns(".git"),
        symlinks=True,
    )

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
        "[built-in options]\n"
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


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=pathlib.Path, required=True)
    parser.add_argument("--root-build", type=pathlib.Path, required=True)
    parser.add_argument("--work", type=pathlib.Path, required=True)
    parser.add_argument("--arch", choices=("aarch64", "x86_64"), required=True)
    parser.add_argument("--backend", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--manifest", type=pathlib.Path, required=True)
    args = parser.parse_args()

    source = args.work / "source"
    build = args.work / "build"
    copy_source(args.root / "external/mesa", source, args.backend)
    cross = args.work / "desktop-cross.ini"
    args.work.mkdir(parents=True, exist_ok=True)
    write_cross_file(cross, args.root, args.root_build, args.arch)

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
            "-Dplatforms=[]",
            "-Dvulkan-drivers=virtio",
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
        ],
        check=True,
        env=environment,
    )
    subprocess.run(
        ["ninja", "-C", str(build), "src/virtio/vulkan/libvulkan_virtio.so"],
        check=True,
        env=environment,
    )
    built = build / "src/virtio/vulkan/libvulkan_virtio.so"
    shutil.copyfile(built, args.output)
    args.manifest.write_text(
        json.dumps(
            {
                "file_format_version": "1.0.0",
                "ICD": {
                    "library_path": "/Desktop/Libraries/libvulkan_virtio.so",
                    "api_version": "1.4.354",
                },
            },
            indent=2,
        )
        + "\n"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
