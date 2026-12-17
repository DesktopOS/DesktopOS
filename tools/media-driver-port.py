#!/usr/bin/env python3
"""Builds Intel's media driver (iHD), the VA-API driver for Intel GPUs, and gmmlib, the library it
lays out surfaces with, against the SDK with their own CMake builds, from patched copies of the
submodules. See ports/media-driver/README.md.

    media-driver-port.py --sdk SDK --stamp STAMP --root DIR --work DIR --intel-virtio LIB
                         --objcopy OBJCOPY --driver FILE --gmm FILE

The copies are made again on every run, as hard links to the submodules' files except where a patch
rewrites one; a rewritten file that comes out as the last run's did keeps that run's time, so each
CMake build is configured once and then left to track its sources. A build is configured again from
nothing when the toolchain or the SDK's flags change, which CMake does not see, and in place when
its definitions do. The driver is linked again whenever the SDK was exported, Mesa's Intel virtio
layer built or gmmlib installed since it was last linked, which CMake does not track either.

The repository is the SDK's source root (library/sdk.md#file-names), so the libraries name their
files as the rest of the system does, relative to it (building.md#file-names)."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compilercache

import toolchain

ROOT = pathlib.Path(__file__).resolve().parent.parent

# The sources the guards below are rewritten in.
SOURCE_SUFFIXES = (".h", ".hpp", ".c", ".cpp")


def run(command: list[str], **options) -> None:
    result = subprocess.run(command, **options)
    if result.returncode != 0:
        sys.stderr.write(f"media-driver-port: command failed ({result.returncode:d}): {' '.join(command)}\n")
        raise SystemExit(result.returncode)


class Tree:
    """A patched copy of a submodule, as hard links to its files until a patch rewrites one."""

    def __init__(self, source: pathlib.Path, destination: pathlib.Path) -> None:
        self.source = source
        self.destination = destination
        self.staging = destination.with_name(destination.name + ".new")
        self.written: set[pathlib.Path] = set()
        shutil.rmtree(self.staging, ignore_errors=True)
        shutil.copytree(source, self.staging, copy_function=os.link, ignore=shutil.ignore_patterns(".git"))

    def write(self, relative: str, text: str) -> None:
        path = self.staging / relative
        path.unlink(missing_ok=True)
        path.write_text(text)
        self.written.add(path)

    def replace_once(self, relative: str, before: str, after: str) -> None:
        text = (self.staging / relative).read_text()
        if text.count(before) != 1:
            raise SystemExit(f"media-driver-port: a patch no longer matches {self.source / relative}")
        self.write(relative, text.replace(before, after))

    def rewrite_token(self, token: str, replacement: str) -> int:
        """Replaces `token` wherever it is a whole word in the sources, returning how many files
        changed."""
        pattern = re.compile(r"\b" + re.escape(token) + r"\b")
        changed = 0
        for path in sorted(self.staging.rglob("*")):
            if path.suffix not in SOURCE_SUFFIXES or not path.is_file():
                continue
            text = path.read_text(errors="surrogateescape")
            rewritten = pattern.sub(replacement, text)
            if rewritten != text:
                path.unlink()
                path.write_text(rewritten, errors="surrogateescape")
                self.written.add(path)
                changed += 1
        return changed

    def finish(self) -> pathlib.Path:
        # A rewritten file the same as last time's keeps its time, so nothing that includes it is
        # compiled again.
        for path in self.written:
            previous = self.destination / path.relative_to(self.staging)
            if previous.is_file() and previous.read_bytes() == path.read_bytes():
                stat = previous.stat()
                os.utime(path, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        shutil.rmtree(self.destination, ignore_errors=True)
        self.staging.rename(self.destination)
        return self.destination


def patch_gmmlib(tree: Tree) -> None:
    # gmmlib's Linux build is the one that is not Windows', and DesktopOS takes it.
    if tree.rewrite_token("__linux__", "__desktopos__") == 0:
        raise SystemExit("media-driver-port: gmmlib no longer tests __linux__")
    # ffsl is in <strings.h>, which glibc's <string.h> includes and mlibc's does not.
    tree.replace_once(
        "Source/GmmLib/TranslationTable/GmmUmdTranslationTable.h",
        "#include <pthread.h>\n#include <string.h>\n",
        "#include <pthread.h>\n#include <string.h>\n#include <strings.h>\n",
    )
    # Static objects' destructors are registered with __cxa_atexit, which runs them when the library
    # is unloaded, rather than with atexit, which would run them at exit after libva unloaded it.
    tree.replace_once("Source/GmmLib/Linux.cmake", "    -fno-use-cxa-atexit\n", "")


def patch_media_driver(tree: Tree) -> None:
    flags = "media_driver/cmake/linux/media_compile_flags_linux.cmake"
    # It defines __linux__ for everything it compiles, which takes the SDK's headers for Linux's.
    tree.replace_once(flags, "        -D__linux__\n", "")
    # As for gmmlib.
    tree.replace_once(flags, "    -fno-use-cxa-atexit\n", "")

    os_dir = "media_softlet/linux/common/os"
    # The DRM headers it carries take any system that is not Linux for a BSD, whose types suit
    # DesktopOS; its ioctl numbers are Linux's, from <sys/ioctl.h>, as Mesa's are.
    tree.replace_once(
        f"{os_dir}/i915/include/uapi/drm.h",
        "#include <stdint.h>\n#include <sys/ioccom.h>",
        "#include <stdint.h>\n#include <sys/ioctl.h>",
    )
    tree.replace_once(
        f"{os_dir}/i915/include/xf86drm.h",
        "#if defined(__linux__)\n\n#define DRM_IOCTL_NR(n)",
        "#if defined(__linux__) || defined(__desktopos__)\n\n#include <sys/ioctl.h>\n#define DRM_IOCTL_NR(n)",
    )
    # Its checks of the device's features print and assert as on Linux.
    tree.replace_once(
        f"{os_dir}/linux_skuwa_debug.h",
        "#elif defined(__linux__) // Linux libskuwa",
        "#elif defined(__linux__) || defined(__desktopos__) // Linux libskuwa",
    )

    # The C for Metal layer's thread ids are Linux's gettid system call, which mlibc offers as a
    # function.
    cm = "media_driver/linux/common/cm/hal/cm_innerdef_os.h"
    tree.replace_once(cm, "#include <sys/syscall.h>\n", "")
    tree.replace_once(cm, "syscall(SYS_gettid)", "gettid()")
    tree.replace_once(f"{os_dir}/xe/mos_bufmgr_xe.c", "#include <sys/syscall.h>\n", "")

    # The decoders record the display's size, which nothing reads, from Android's framebuffer
    # device; with none, their 1280x720 default stands.
    no_framebuffer = """    struct
    {
        uint32_t xres;
        uint32_t yres;
    } vsinfo = {};
"""
    tree.replace_once("media_driver/linux/common/ddi/media_libva.cpp", "#include <linux/fb.h>\n", "")
    decode = "media_softlet/linux/common/codec/ddi/dec/ddi_decode_functions.cpp"
    tree.replace_once(decode, "#include <linux/fb.h>\n", "")
    tree.replace_once(
        decode,
        """    int32_t fd  = -1;
    struct fb_var_screeninfo vsinfo;
    vsinfo.xres = 0;
    vsinfo.yres = 0;

    fd = open("/dev/graphics/fb0",O_RDONLY);
    if (fd >= 0)
    {
        if (ioctl(fd, FBIOGET_VSCREENINFO, &vsinfo) < 0)
        {
            DDI_CODEC_NORMALMESSAGE("ioctl: fail to get display information!\\n");
        }
        close(fd);
    }
    else
    {
        DDI_CODEC_NORMALMESSAGE("GetDisplayInfo: cannot open device!\\n");
    }
""",
        no_framebuffer,
    )
    legacy_decode = "media_driver/linux/common/codec/ddi/media_libva_decoder.cpp"
    tree.replace_once(legacy_decode, "#include <linux/fb.h>\n", "")
    tree.replace_once(
        legacy_decode,
        """    int32_t fd                            = -1;
    struct fb_var_screeninfo              vsinfo;
    vsinfo.xres                           = 0;
    vsinfo.yres                           = 0;

    fd = open("/dev/graphics/fb0",O_RDONLY);
    if(fd >= 0)
    {
        if(ioctl(fd, FBIOGET_VSCREENINFO, &vsinfo) < 0)
        {
            DDI_NORMALMESSAGE("ioctl: fail to get display information!\\n");
        }
        close(fd);
    }
    else
    {
        DDI_NORMALMESSAGE("GetDisplayInfo: cannot open device!\\n");
    }
""",
        no_framebuffer,
    )

    # The dma-buf header takes its types from Linux's; drm.h has them.
    tree.replace_once(f"{os_dir}/xe/include/dma-buf.h", "#include <linux/types.h>\n", '#include "drm.h"\n')
    # The DRM header it uses outside Linux, for mos_query_device_type, which glibc's <stdio.h>
    # declares errno and strerror for.
    tree.replace_once(
        f"{os_dir}/i915/include/mos_bufmgr_api.h",
        "#include <stdio.h>\n",
        "#include <errno.h>\n#include <stdio.h>\n#include <string.h>\n",
    )
    # mlibc's pthread_t is a pointer; the thread's id is gettid's.
    tree.replace_once(
        f"{os_dir}/osservice/mos_utilities_specific.cpp",
        "    return (uint32_t)pthread_self();\n",
        "    return (uint32_t)gettid();\n",
    )
    # The legacy platforms' dual-VDBox balancing shares a System V semaphore between processes,
    # which mlibc does not offer, and never runs on Panther Lake, whose contexts are the newer
    # layer's; it compiles with Linux's value for the one command mlibc lacks.
    for source in (
        "media_driver/linux/common/os/mos_os_specific.c",
        "media_driver/linux/common/os/mos_context_specific.cpp",
    ):
        tree.replace_once(source, "semctl(semid, 0, GETZCNT, 0)", "semctl(semid, 0, 15 /* GETZCNT */, 0)")
    # drmGetDevice, which gives the adapter's PCI address to logs, finds only device nodes; DesktopOS
    # has none.
    tree.replace_once("cmrtlib/linux/hardware/drm_device.h", "    return maj == DRM_MAJOR;\n", "    return false;\n")


def connect_media_driver(tree: Tree) -> None:
    """Has the driver reach the GPU through Mesa's Intel virtio layer, as ANV does
    (ports/mesa/README.md#anv), in place of a DRM device."""
    os_dir = "media_softlet/linux/common/os"
    tree.write(
        f"{os_dir}/i915/include/intel_virtio_desktop.h",
        (ROOT / "ports" / "media-driver" / "intel_virtio_desktop.h").read_text(),
    )
    include = '#include "intel_virtio_desktop.h"\n'

    # Every DRM call goes through the layer, which passes those for other descriptors, such as a
    # dma-buf's, on to ioctl.
    drm = f"{os_dir}/i915/xf86drm.c"
    tree.replace_once(drm, '#include "xf86drm.h"\n', '#include "xf86drm.h"\n' + include)
    tree.replace_once(drm, "    ret = ioctl(fd, request, arg);\n", "    ret = intel_virtio_ioctl(fd, request, arg);\n")

    # The layer speaks xe alone, which it says without DRM_IOCTL_VERSION.
    api = f"{os_dir}/i915/include/mos_bufmgr_api.h"
    tree.replace_once(api, '#include "drm.h"\n', '#include "drm.h"\n' + include)
    tree.replace_once(
        api,
        "    int device_type = DEVICE_TYPE_COUNT;\n    drm_version_t version;\n",
        "    int device_type = DEVICE_TYPE_COUNT;\n"
        "    if (is_intel_virtio_fd(fd))\n"
        "    {\n"
        "        return intel_virtio_is_xe(fd) ? DEVICE_TYPE_XE : DEVICE_TYPE_COUNT;\n"
        "    }\n"
        "    drm_version_t version;\n",
    )

    # libva-desktop gives the driver no descriptor, so it makes its own, an eventfd that names no
    # file, as ANV does, and connects it. The last vaTerminate ends the connection and closes it.
    util = "media_driver/linux/common/ddi/media_libva_util.cpp"
    tree.replace_once(
        util, '#include "media_libva_util.h"\n', '#include "media_libva_util.h"\n#include <sys/eventfd.h>\n' + include
    )
    tree.replace_once(
        util,
        """    hDevice = open (devName, O_RDWR);
    if (-1 == hDevice)
    {
        DDI_ASSERTMESSAGE("Cannot open '%s': %d, %s.", devName, errno, strerror (errno));
        return -1;
    }

    if (-1 == fstat (hDevice, &st))
    {
        DDI_ASSERTMESSAGE("Cannot identify '%s': %d, %s.", devName, errno, strerror (errno));
        close(hDevice);
        return -1;
    }

    if (!S_ISCHR (st.st_mode))
    {
        DDI_ASSERTMESSAGE("%s is no device.", devName);
        close(hDevice);
        return -1;
    }
    return hDevice;
""",
        """    hDevice = eventfd(0, EFD_CLOEXEC);
    if (-1 == hDevice)
    {
        DDI_ASSERTMESSAGE("Cannot make a descriptor for the GPU: %d, %s.", errno, strerror (errno));
        return -1;
    }

    int32_t connected = intel_virtio_init_fd(hDevice);
    if (connected <= 0)
    {
        DDI_ASSERTMESSAGE("Cannot reach an Intel GPU's xe native context: %d.", connected);
        close(hDevice);
        return -1;
    }
    return hDevice;
""",
    )
    disconnect = """    MOS_Delete(mediaCtx);
    mediaCtx         = nullptr;
    ctx->pDriverData = nullptr;

    // The descriptor DdiMedia_GetDeviceFD made.
    struct drm_state *drmState = (struct drm_state *)ctx->drm_state;
    if (drmState && drmState->fd >= 0)
    {
        intel_virtio_unref_fd(drmState->fd);
        close(drmState->fd);
        drmState->fd = -1;
    }
"""
    terminate = """    MOS_Delete(mediaCtx);
    mediaCtx         = nullptr;
    ctx->pDriverData = nullptr;
"""
    for source in (
        "media_driver/linux/common/ddi/media_libva.cpp",
        "media_softlet/linux/common/ddi/media_libva_interface_next.cpp",
    ):
        text = (tree.staging / source).read_text()
        first = text.index("#include")
        tree.write(source, text[:first] + include + text[first:])
        tree.replace_once(source, terminate, disconnect)

    # Buffers are mapped whole through the layer, which needs no offset, and their size is the
    # layer's to say.
    bufmgr = f"{os_dir}/xe/mos_bufmgr_xe.c"
    tree.replace_once(bufmgr, '#include "xf86drm.h"\n', '#include "xf86drm.h"\n' + include)
    tree.replace_once(
        bufmgr,
        """        struct drm_xe_gem_mmap_offset mmo;
        memclear(mmo);
        mmo.handle = bo->handle;
        ret = drmIoctl(bufmgr_gem->fd, DRM_IOCTL_XE_GEM_MMAP_OFFSET, &mmo);
        if (ret)
        {
            bufmgr_gem->m_lock.unlock();
            return ret;
        }

        bo_gem->mem_virtual = drm_mmap(0, bo->size, PROT_READ | PROT_WRITE,
            MAP_SHARED, bufmgr_gem->fd, mmo.offset);
""",
        """        bo_gem->mem_virtual = intel_virtio_bo_mmap(bufmgr_gem->fd, bo->handle, bo->size, nullptr);
""",
    )
    tree.replace_once(
        bufmgr,
        "            drm_munmap(bo_gem->mem_virtual, bo_gem->bo.size);\n",
        "            intel_virtio_bo_unmap(bufmgr_gem->fd, bo_gem->gem_handle);\n",
    )
    tree.replace_once(
        bufmgr,
        "    ret = lseek(prime_fd, 0, SEEK_END);\n",
        "    ret = intel_virtio_bo_size(bufmgr_gem->fd, handle);\n",
    )

    # The GPU driver maps memory write-back for the processor and takes only PAT indices the GPU
    # snoops through (drivers/intelgpu/README.md#page-tables): 1, cached and one-way coherent, and
    # the compressed index its capset names where it offers compression. A binding at an index
    # gmmlib compresses at, one its Xe2 table marks (GmmXe2_LPGCachePolicy.cpp) or the coherent
    # compressed 16 it gives Panther Lake, takes the driver's compressed index; every other
    # binding, and every binding where the driver compresses nothing, takes 1.
    tree.replace_once(
        bufmgr,
        "static int __mos_vm_bind_xe(",
        """static uint16_t desktop_pat_index(int fd, uint16_t pat_index)
{
    switch (pat_index)
    {
    case 9: case 10: case 11: case 12: case 14: case 15: case 16: case 21: case 25: case 29:
    {
        uint32_t compressed = intel_virtio_xe_compressed_pat(fd);
        return compressed ? (uint16_t)compressed : 1;
    }
    default:
        return 1;
    }
}

static int __mos_vm_bind_xe(""",
    )
    tree.replace_once(
        bufmgr,
        "    bind.bind.pat_index = pat_index;\n",
        "    bind.bind.pat_index = desktop_pat_index(fd, pat_index);\n",
    )

    # Nothing on DesktopOS waits on a dma-buf's implicit fences (drivers/video.md), which the
    # driver otherwise reads and sets around every submission that touches a shared buffer, so
    # shared buffers are ordered as the driver's own are, by its timelines.
    tree.replace_once(
        bufmgr,
        "            if (exec_bo_gem->is_imported || exec_bo_gem->is_exported)\n            {\n"
        "                //external bo, need to export its syncobj everytime.\n",
        "            if (false)\n            {\n                //external bo, need to export its syncobj everytime.\n",
    )

    # Panther Lake compresses where the GPU driver offers compression, which the driver learns with
    # the rest of its device's description. Its surfaces are then compressed by default, which
    # upstream's Linux build leaves to the "Enable Compressible Surface Creation" setting, since a
    # frame there may go to programs that cannot read compressed memory; here a decoded frame goes
    # to ANV, which can (ports/mesa/README.md#anv). Where the driver compresses nothing, the
    # features say so, in the driver and in what it gives gmmlib, as the DISABLE_MMC setting would.
    tree.replace_once(
        f"{os_dir}/linux_system_info.h",
        "    uint32_t isServer : 1;\n",
        "    uint32_t isServer : 1;\n    uint32_t hasCompression : 1;\n",
    )
    tree.replace_once(
        bufmgr,
        "    drvInfo->hasHuc = 1;\n",
        "    drvInfo->hasHuc = 1;\n    drvInfo->hasCompression = intel_virtio_xe_compressed_pat(fd) != 0;\n",
    )
    ptl = "media_softlet/linux/xe3_lpm/ddi"
    tree.replace_once(
        f"{ptl}/media_sysinfo_ptl.cpp",
        "    bool disableMMC = false;\n",
        "    bool disableMMC = !drvInfo->hasCompression;\n",
    )
    tree.replace_once(
        f"{ptl}/media_sku_wa_ptl.cpp",
        "    MEDIA_WR_SKU(skuTable, FtrE2ECompression, 1);\n    MEDIA_WR_SKU(skuTable, FtrXe2Compression , 1);\n",
        "    MEDIA_WR_SKU(skuTable, FtrE2ECompression, drvInfo->hasCompression);\n"
        "    MEDIA_WR_SKU(skuTable, FtrXe2Compression , drvInfo->hasCompression);\n",
    )
    tree.replace_once(
        f"{ptl}/media_sku_wa_ptl.cpp",
        "    // Create uncompressible surface by default\n"
        "    MEDIA_WR_SKU(skuTable, FtrCompressibleSurfaceDefault, 0);\n",
        "    MEDIA_WR_SKU(skuTable, FtrCompressibleSurfaceDefault, drvInfo->hasCompression);\n",
    )


# The driver's build, apart from the paths: Panther Lake's media, which Wildcat Lake's is, and Meteor,
# Arrow and Lunar Lake's, whose code Panther Lake's builds on, without the earlier generations, the
# discrete GPUs or the C for Metal runtime and tests. Its shaders are the full build's, with those
# shipped without sources; see ports/media-driver/README.md#the-build.
MEDIA_DRIVER_DEFINITIONS = {
    "ENABLE_KERNELS": "ON",
    "ENABLE_NONFREE_KERNELS": "ON",
    "BUILD_CMRTLIB": "OFF",
    "MEDIA_RUN_TEST_SUITE": "OFF",
    "MEDIA_BUILD_FATAL_WARNINGS": "OFF",
    "INSTALL_DRIVER_SYSCONF": "OFF",
    "GEN8": "OFF",
    "GEN9": "OFF",
    "GEN11": "OFF",
    "GEN12": "OFF",
    "BMG": "OFF",
    "NVL": "OFF",
    "CRI": "OFF",
}


def digest(value) -> str:
    return hashlib.sha256(json.dumps(value, sort_keys=True).encode()).hexdigest()


class CMakeBuild:
    """A CMake build configured against the SDK: again from nothing when its identity changes, as
    CMake keeps what it learned of the compiler, and in place when only its definitions do."""

    def __init__(
        self, directory: pathlib.Path, source: pathlib.Path, definitions: dict[str, str], identity: dict
    ) -> None:
        self.directory = directory
        marker = directory / "configuration"
        configuration = {"identity": digest(identity), "definitions": digest(definitions)}
        try:
            configured = json.loads(marker.read_text())
        except (OSError, ValueError):
            configured = {}
        if configured.get("identity") != configuration["identity"] or not (directory / "build.ninja").exists():
            shutil.rmtree(directory, ignore_errors=True)
            configured = {}
        if configured != configuration:
            command = ["cmake", "-G", "Ninja", "-S", str(source), "-B", str(directory)]
            command += ["-D" + name + "=" + value for name, value in definitions.items()]
            run(command)
            marker.write_text(json.dumps(configuration))

    def build(self, *targets: str) -> None:
        run(["ninja", "-C", str(self.directory), *targets])


def install(built: pathlib.Path, output: pathlib.Path, objcopy: str) -> None:
    """Copies a library out with the debug data the SDK's link split from it, which is renamed
    after the output and the library's link to it with it."""
    debug = output.with_name(output.name + ".dbg")
    shutil.copyfile(built, output)
    shutil.copyfile(built.with_name(built.name + ".dbg"), debug)
    run([objcopy, "--remove-section=.gnu_debuglink", "--add-gnu-debuglink=" + str(debug), str(output)])


def relink_if_older(built: pathlib.Path, *inputs: pathlib.Path) -> None:
    """Removes `built` when an input it was linked against is newer, which CMake does not track,
    so that the next build links it again."""
    try:
        linked = built.stat().st_mtime_ns
    except FileNotFoundError:
        return
    if any(path.stat().st_mtime_ns > linked for path in inputs):
        built.unlink()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sdk", required=True, type=pathlib.Path, help="the SDK directory")
    parser.add_argument("--stamp", required=True, type=pathlib.Path, help="the SDK export's stamp")
    parser.add_argument("--root", required=True, type=pathlib.Path, help="the repository")
    parser.add_argument("--work", required=True, type=pathlib.Path, help="the directory to build in")
    parser.add_argument("--intel-virtio", required=True, type=pathlib.Path, help="Mesa's libintel_virtio.so")
    parser.add_argument("--objcopy", required=True)
    parser.add_argument("--driver", required=True, type=pathlib.Path, help="where to copy iHD_drv_video.so")
    parser.add_argument("--gmm", required=True, type=pathlib.Path, help="where to copy gmmlib")
    options = parser.parse_args()
    for name in ("sdk", "stamp", "root", "work", "intel_virtio", "driver", "gmm"):
        setattr(options, name, getattr(options, name).resolve())
    os.environ["DESKTOP_SOURCE_ROOT"] = str(options.root)
    compilercache.use_for_sdk()

    description = json.loads((options.sdk / "share" / "desktop-sdk.json").read_text())
    identity = {
        "toolchain": toolchain.read_json(toolchain.INSTALL_STAMP),
        "compile": description["compile"],
        "link": description["link"],
        # The driver adds flags of its own, such as the file prefix maps, which CMake does not see change.
        "driver": hashlib.sha256((options.sdk / "bin" / "desktop-cc").read_bytes()).hexdigest(),
        "source root": str(options.root),
    }
    options.work.mkdir(parents=True, exist_ok=True)
    common = {
        "CMAKE_TOOLCHAIN_FILE": str(options.sdk / "share" / "toolchain.cmake"),
        "CMAKE_BUILD_TYPE": "Release",
        # Linux's compilers define _GNU_SOURCE in C++, which glibc's headers take to declare
        # everything, and both projects are written for that; their C is compiled the same way.
        "CMAKE_C_FLAGS": "-D_GNU_SOURCE",
        "CMAKE_CXX_FLAGS": "-D_GNU_SOURCE",
    }

    gmm_tree = Tree(ROOT / "external" / "gmmlib", options.work / "gmmlib")
    patch_gmmlib(gmm_tree)
    gmm_source = gmm_tree.finish()
    gmm_install = options.work / "gmmlib-install"
    gmm = CMakeBuild(
        options.work / "gmmlib-build",
        gmm_source,
        {**common, "CMAKE_INSTALL_PREFIX": str(gmm_install), "RUN_TEST_SUITE": "OFF"},
        identity,
    )
    gmm.build()
    gmm.build("install")

    driver_root = ROOT / "external" / "media-driver"
    # The commit the driver names after its version in its vendor string, which it would otherwise
    # read from the repository its copy is in, this one.
    commit = subprocess.run(
        ["git", "-C", str(driver_root), "rev-parse", "--short", "HEAD"], capture_output=True, text=True, check=True
    ).stdout.strip()
    driver_tree = Tree(driver_root, options.work / "media-driver")
    patch_media_driver(driver_tree)
    connect_media_driver(driver_tree)
    driver_source = driver_tree.finish()
    driver = CMakeBuild(
        options.work / "media-driver-build",
        driver_source,
        {
            **common,
            **MEDIA_DRIVER_DEFINITIONS,
            # pkg-config finds gmmlib's package where its build installed it.
            "CMAKE_PREFIX_PATH": str(gmm_install),
            # The Intel virtio layer the patches call, linked by its path, as it is not in the SDK.
            "CMAKE_SHARED_LINKER_FLAGS": str(options.intel_virtio),
            # Libraries load from /Desktop/Libraries, not where the build found them.
            "CMAKE_SKIP_RPATH": "ON",
            "GIT_COMMIT": commit,
        },
        identity,
    )
    built_driver = driver.directory / "media_driver" / "iHD_drv_video.so"
    relink_if_older(built_driver, options.stamp, options.intel_virtio, gmm_install / "lib" / "libigdgmm.so.12")
    driver.build("iHD_drv_video")

    install(built_driver, options.driver, options.objcopy)
    built_gmm = (gmm_install / "lib" / "libigdgmm.so.12").resolve()
    install(gmm.directory / "Source" / "GmmLib" / built_gmm.name, options.gmm, options.objcopy)
    return 0


if __name__ == "__main__":
    sys.exit(main())
