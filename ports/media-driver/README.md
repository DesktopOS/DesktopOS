# Intel's media driver

DesktopOS builds [Intel's media driver](../../external/media-driver) (iHD), the VA-API driver
for Intel GPUs, at release 26.4.3 (`intel-media-26.4.3`), and [gmmlib](../../external/gmmlib), the
library it lays out surfaces with, at release 22.10.2 (`intel-gmmlib-22.10.2`). They
are built for x86-64 into `/Desktop/Libraries/iHD_drv_video.so` and
`/Desktop/Libraries/libigdgmm.so.12` in test and production system images.
[libva-desktop](../libva/README.md#the-display) names the driver on a machine whose GPU speaks the
[xe native context](../../drivers/gpu.md#the-intel-native-context), as the Intel GPU driver's does.
[drivers/video.md](../../drivers/video.md) is the plan it serves.

## The build

[tools/media-driver-port.py](../../tools/media-driver-port.py) builds each project with its own
CMake build against [the SDK](../../library/sdk.md), from a copy of the submodule that the script
patches, and [library/media-driver](../../library/media-driver/meson.build) runs it after the SDK
and the Mesa port. The patches are of three kinds:

- Linux's build. The driver defines `__linux__` for everything it compiles, which the copy
  drops, and gmmlib's Linux code is taken for DesktopOS's (`__desktopos__`). Neither registers
  static destructors with `atexit`, which would run them after libva unloaded the library. The DRM
  headers the driver carries take their types from their BSD branch and their ioctl numbers
  from `<sys/ioctl.h>`, Linux's, as Mesa's do. Android's framebuffer device, which the decoders
  ask for the display's size and nothing reads, is not asked. The System V semaphores the
  earlier generations share between processes, which mlibc does not offer, are compiled but never
  reached on the generations built here.
- The GPU. The driver reaches it through [Mesa's Intel virtio layer](#the-intel-virtio-layer).
- What the GPU driver allows. See [Memory](#memory) and [Synchronization](#synchronization).

The driver is built for Panther Lake, whose media Wildcat Lake's is, and for Meteor, Arrow and
Lunar Lake, since Panther Lake's code builds on theirs; the generations before them, the discrete
GPUs, the C for Metal runtime and the tests are left out. It is upstream's full-feature build,
whose shaders include those Intel ships compiled in the repository, without sources, alongside
the ones built from source. On Panther Lake the compiled ones do the video processing the others
cannot: de-noising, skin-tone enhancement, total color control, HDR10 tone mapping and 3D lookup
tables (upstream's
[feature tables](../../external/media-driver/README.md#video-processing-features)), and copies
on the render engine. Decoding and encoding need none of them. They make the driver 1.4 MB
larger.

## The Intel virtio layer

[The Mesa port](../mesa/README.md#anv) builds Mesa's Intel virtio layer, which ANV reaches the GPU
through, a second time on its own as `/Desktop/Libraries/libintel_virtio.so`, which exports only
its `intel_virtio_*` entry points; [intel_virtio_desktop.h](intel_virtio_desktop.h) declares them
for the driver. The driver calls it where it would use a DRM device:

- libva-desktop gives the driver no descriptor (its DRM state says `-1`), so the driver makes its
  own, an `eventfd` that names no file, as ANV does, and connects it to the GPU service. The last
  `vaTerminate` ends the connection and closes it.
- Every DRM request goes through the layer, which turns xe's into the protocol's commands and
  passes those for other descriptors, such as a dma-buf's, on to `ioctl`. The layer says the
  device speaks xe, which the driver would otherwise learn from `DRM_IOCTL_VERSION`.
- A buffer is mapped whole through libgpu, with no offset to ask for, and an imported buffer's
  size comes from the GPU service, where the driver would seek to the end of the dma-buf.

## Memory

The GPU driver maps memory write-back for the processor and accepts only PAT indices the GPU
snoops through ([Page tables](../../drivers/intelgpu/README.md#page-tables)): 1, cached and
one-way coherent, and the compressed index its capset names where it offers
[compression](../../drivers/intelgpu/README.md#compression). A binding at an index gmmlib
compresses at takes the compressed index, and every other binding 1, whatever caching gmmlib
chose.

Where the GPU driver offers compression, the driver's feature tables for Panther Lake say so, and
it compresses its surfaces by default: those `vaCreateSurfaces` makes, which it decodes and
processes into, and those it makes for itself that allow it. Of those, the ones bound compressed
are Tile4, of a format the driver can copy, and larger than 64 pixels each way
(`MosInterface::GetPATIndexFromGmm`). Upstream's Linux build compresses nothing unless its
"Enable Compressible Surface Creation" setting asks; a surface there may go to programs that
cannot read compressed memory, where here a decoded frame goes to ANV, which reads it
([ANV](../mesa/README.md#anv)). An exported surface says it is compressed
with the modifier `I915_FORMAT_MOD_4_TILED_LNL_CCS`, whose compression on Xe2 and later has no
planes of its own, and which any engine reading through a compressed index decompresses. The
driver decompresses a surface before the processor reads or writes it through VA-API
(`vaDeriveImage`'s mapping, `vaGetImage`, `vaPutImage`). Where the GPU driver compresses nothing,
as with `intelgpu.compression=0`, the feature tables say so, in the driver and in what it gives
gmmlib, as its `DISABLE_MMC` setting would, and every binding takes index 1.

Buffers in the program's own memory (`VA_SURFACE_ATTRIB_MEM_TYPE_USER_PTR`) are refused, since
the protocol does not bind them.

## Synchronization

The driver orders its own work by timelines, one per queue, and waits on them for
`vaSyncSurface`. Around every submission touching a buffer it shares with another program, it
would also read and set the dma-buf's implicit fences, which nothing on DesktopOS waits on
([drivers/video.md](../../drivers/video.md)); the port skips that, and shared buffers are ordered
as its own are. A program that hands a decoded surface on waits for it first, as Chromium does
with `vaSyncSurface`.

## Tests

The TestSuite's `useVaapi` loads the driver on x86-64, which needs gmmlib and the layer to load,
and runs vainfo, which must succeed where the Intel GPU driver serves a GPU
([ports/libva](../libva/README.md#tests)). On the XPS 13 vainfo succeeds with it (2026-12-02).

The licenses of [the driver](../../external/media-driver/LICENSE.md) and of
[gmmlib](../../external/gmmlib/LICENSE.md) are installed as `/Desktop/Licenses/media-driver` and
`/Desktop/Licenses/gmmlib`.
