# Mesa port

Mesa is pinned to `fdf425f62482414d8de33b623f2519819b5cb6a0`
(upstream `mesa-26.3.3`), libdrm to `libdrm-2.4.134`, and the Venus protocol, which Venus's
headers are generated from, to `v1.1.3`, the release Mesa's wrap names. Their licenses are in
[external/mesa/docs/license.rst](../../external/mesa/docs/license.rst) and at the top of
each libdrm and Venus protocol source file.

The port builds these drivers against the DesktopOS C runtime, all over the
[native GPU service](../../drivers/gpu.md) through `libgpu.so`:

- **Venus** (`libvulkan_virtio.so`), on both architectures, for the virtio-gpu device
  of a virtual machine.
- **RADV** (`libvulkan_radeon.so`) with the ACO compiler, on x86-64 only, for the AMD
  GPU the [amdgpu driver](../../drivers/amdgpu/README.md) serves.
- **radeonsi**'s VA-API driver (`radeonsi_drv_video.so`), on x86-64 only, for the same GPU's
  video engine; see [drivers/video.md](../../drivers/video.md).
- **ANV** (`libvulkan_intel.so`), on x86-64 only, for the Xe3 GPU the
  [Intel GPU driver](../../drivers/intelgpu/README.md) serves, with the Intel virtio layer it
  reaches the GPU through also built on its own (`libintel_virtio.so`) for Intel's media driver.
- **Honeykrisp** (`libvulkan_asahi.so`), on aarch64 only, for the GPU of an Apple silicon Mac, which
  the [Apple GPU driver](../../drivers/applegpu/README.md) serves.

[mesa-port.py](../../tools/mesa-port.py) makes a build-local hard-linked source tree,
replaces the transport backends and patches the few places the C library differs, then
builds the drivers in one Meson configuration. The pinned submodules remain unmodified.
The drivers are installed under `/Desktop/Libraries`, the Vulkan ones with their manifests, stripped, with
their debug data in `.dbg` files beside them in the build directory, where
[faults.py](../../tools/faults.py) finds them; see
[library/loader.md](../../library/loader.md#locating-a-fault). The Khronos loader opens a
driver only when an application requests Vulkan; CPU drawing does not load one.

The port names its host system `managarm`, whose C library headers mlibc's are, so Mesa
and libdrm treat it as a system with DRM. libdrm is built as Mesa's own subproject from
the submodule and linked into the drivers, which are its only users. Linked statically,
`libdrm_amdgpu`'s handle table would collide with gallium's `util/u_handle_table.c` in the VA
driver, so the port renames libdrm's, which Linux keeps apart by making `libdrm_amdgpu` a shared
library. The Venus protocol, whose headers the build generates, is a subproject from its
submodule the same way.

Building RADV needs the build machine's `glslangValidator` for its BVH and radix-sort shaders;
Meson says so if it is missing. Building ANV needs a SPIRV-LLVM-Translator, the LLVM it is built
against with that LLVM's libclc, and SPIRV-Tools, from Homebrew or Ubuntu's packages
([README.md](../../README.md#build-it)): the script builds Mesa's `mesa_clc` and `vtn_bindgen2` with
them for the build machine, from the unpatched submodule, to compile ANV's internal OpenCL shaders,
and says so if any is missing. Building Honeykrisp needs the same, for its own such shaders, which
Mesa's `asahi_clc`, built with the other two, turns into the GPU's code.

## Venus

[vn_renderer_desktop.c](vn_renderer_desktop.c) replaces Venus's renderer backend. It uses
`libgpu.so` for Venus capset discovery, context and blob creation, bounded mappings,
command submission and completion. A submit returns once the command is queued; its sync
values are published when the driver's progress page reports it complete, which any wait
or sync read checks first. Waits block on the progress page in slices of at most 2 ms,
since a sync written by the CPU changes nothing the driver reports. Memory allocated for
export, as `VK_EXT_external_memory_dma_buf` and `VK_KHR_external_memory_fd` describe it, is a
shareable blob, and exporting it gives libgpu's descriptor for it, as RADV's does; Venus
advertises those extensions only where the host does, as UTM 5.0.9 does (see
[the UTM runtime](../../tools/utm/README.md#scanout-of-venus-memory)). Importing memory and
external synchronization are not advertised.

Venus's renderer on the host makes all host-visible memory exportable. Intel's driver, ANV, gives
exportable memory caching its GPU does not snoop, whatever the memory's type, while the renderer
reports memory of a cached coherent type as cached, so the guest maps it cached and reads lines the
GPU has since written past. Where the host's driver is ANV and has an uncached coherent type as
well, [mesa-port.py](../../tools/mesa-port.py) therefore gives the cached types as not coherent.
Programs flush and invalidate such memory, and on x86-64 the backend does that with `CLFLUSH`,
since the cache system calls do nothing there. The uncached type also needs KVM to honor the guest's
caching, which the release's `run.sh` asks for ([release.py](../../tools/release.py)). This is read
from the sources of Mesa 26.3.3 and virglrenderer; the suite's hosts have no Intel GPU, so it never
takes this path.

On 2026-09-26, `tools/run.py test <arch> --headless --graphics vulkan` on UTM 5.0.6
reported "Virtio-GPU Venus (Apple M1 Pro)", Vulkan 1.1, for both aarch64 and x86_64, and
the submission completed. The compositor does not load the ICD.

## RADV

RADV and Mesa's `amdgpu_virtio` layer run above `vdrm`, the transport of the amdgpu
native-context protocol; [gpu.md](../../drivers/gpu.md#the-amd-native-context) describes the
design. They are unmodified but for the transport and one change to how `amdgpu_virtio` shares
a device:

- `amdgpu_virtio` gives each open in a process the device already open there, as libdrm does
  for one file descriptor, and with no descriptor any open device matches. Once the driver has
  reported that device's context lost, through the shared page's `async_error`, every context
  on it reports a reset. So an open passes over such a device and connects anew: a Vulkan
  device made after a GPU reset, as the compositor makes to compose on the GPU again, gets a
  context of its own while the lost one's last users let it go.

- [vdrm_desktop.c](vdrm_desktop.c) replaces vdrm's virtio-gpu and vtest backends. Commands
  are submitted on a `libgpu` context's timelines: timeline 0 for those the service
  answers at once, and the timeline numbered like the ring for a `CS_SUBMIT`. The
  response memory is the context's first blob. A buffer is made by running its
  `GEM_NEW` and then creating the blob it names. `vdrm_bo_unmap`, which the port adds,
  undoes a mapping through `libgpu`, since amdvgpu would otherwise `munmap` a region
  `libgpu` owns. A buffer is exported as the descriptor `libgpu` gives in place of a
  dma-buf, and imported from one by attaching its blob to the context
  ([Sharing memory between contexts](../../drivers/gpu.md#sharing-memory-between-contexts)):
  `dmabuf_to_handle` gives each import a handle of its own, and `vdrm_bo_size`, which
  the port adds, gives amdvgpu the blob's size, which it would otherwise seek a dma-buf
  for.
- The same file keeps DRM syncobjs in the process as chains of points, binary syncobjs as
  point 0, each point waiting for the submissions still running. It offers everything
  the Vulkan runtime's syncobj type uses, including timelines and `WAIT_AVAILABLE`. The
  service queues a submission only once its dependencies have completed, so a submission
  first waits in the process for the syncobjs it waits on. Those on its own ring are not
  waited for, since a ring runs its work in order. The runtime submits only once every
  wait has been submitted, so that wait is for the GPU alone, but it holds vdrm's
  submission lock meanwhile.
- What a syncobj waits for leaves the driver as a sync file, which is how RADV gives and
  takes Vulkan's `SYNC_FD` semaphores and fences: exporting one gives libgpu's
  [sync file](../../library/gpu/README.md#sync-files) for its submissions, and importing one
  this context made gives its submissions back, so a device in the same process waits for
  another's work as for its own, without the processor where both are on one ring.
  Because `amdgpu_virtio` gives a process one device, every RADV device in it shares the
  one context. Any other sync file, such as one radeonsi's context made or another process
  passed, is kept duplicated and waited for until it is readable, rechecked every 2 ms. A
  syncobj itself has no descriptor, so `OPAQUE_FD` semaphores cannot be shared, and an
  export of a syncobj that waits for sync files from elsewhere as well as submissions
  waits for those first, on the processor. vkinfo hands a sync file from one RADV device
  to another in the suite ([apps/testsuite](../../apps/testsuite/README.md)), which has not
  yet run on the laptop with it; libgpu's side is checked by the suite under Venus.
- [radv_desktop.c](radv_desktop.c) replaces RADV's DRM enumeration. It opens the first `gpu`
  device speaking the native-context protocol, and makes the physical device down the path
  RADV takes for `AMD_FORCE_VPIPE`, with no file descriptor. A machine without such a
  GPU reports no device.

Mesa uses native thread-local storage, including ACO's instruction allocator and
Venus's call-once context. Libraries opened at runtime receive per-thread blocks through
the [TLS runtime](../../library/loader.md#thread-local-storage).

The TestSuite's vkinfo and Graphite checks expect a device wherever the amdgpu driver
serves one. On 2026-09-29, the production build of c8cdd507 netbooted on the HP EliteBook
745 G6 (Picasso) passed both: vkinfo's fenced submission completed on "AMD Radeon Vega 8
Graphics (RADV RAVEN)", and Graphite drew and read back its frames there (the first in
201 ms, including shader compilation, the next in 1.3 ms).

## ANV

ANV runs above Mesa's Intel virtio layer (`src/intel/dev/virtio`) and the same `vdrm` transport as
RADV, speaking the [xe native context](../../drivers/gpu.md#the-intel-native-context). Upstream's
layer speaks i915's native context alone, which ANV cannot use for Xe3, so the port gives it xe's
side and leaves ANV's xe backend to drive it as it drives xe:

- [xe_virtio_desktop.c](xe_virtio_desktop.c) connects with the xe context type, checks the
  protocol's major version, and turns each xe request ANV makes into the protocol's command:
  queries in parts, a buffer as its `GEM_CREATE` and then the blob it names, VMs, exec queues each
  on a timeline of its own, binds, and execs on their queue's timeline. DRM's own requests
  (syncobjs, `GEM_CLOSE`, prime) take the layer's existing paths, and syncobjs stay in the
  process as RADV's do, the sync files they import and export too, which upstream's layer would
  ask a DRM node for. `DRM_IOCTL_XE_GEM_MMAP_OFFSET` answers 0, since a map goes through libgpu.
  [Linux's Mesa](../../services/vms.md#the-gpu) is given the same file through the SDK. There DRM's own
  requests go to Linux's virtio-gpu node.
- The layer finds its device by the descriptor ANV opened. [anv_desktop.c](anv_desktop.c) replaces
  ANV's DRM enumeration with one device whose nodes name no file, and what ANV opens for the
  render node, for the physical device and each logical device, is an `eventfd`, so a process
  whose file view holds no `/dev`, as Chromium's GPU process's does not, finds the device too.
  Every descriptor the layer is given stands for the GPU service, which it reaches through libgpu,
  and a machine without the Intel driver's GPU fails the connect and reports no device. ANV reads
  the PCI identity from the capset. The C library cannot tell whether two descriptors share a
  description, so the layer also matches the descriptor it was given.
- An imported buffer's size comes from the GPU service, as amdgpu's does, where ANV would seek to
  the end of the dma-buf: the descriptor standing for it is a
  [handle descriptor](../../services/files.md#handle-descriptors), which cannot be seeked.
- A buffer's mapping is libgpu's, of the whole buffer, and [vdrm_desktop.c](vdrm_desktop.c) counts
  its users, so ANV's several maps of one buffer share it. ANV neither trims a mapping nor
  `munmap`s one, and does not offer `VK_EXT_map_memory_placed`, which maps where the application
  asks.
- The driver maps every buffer write-back for the processor and takes only the PAT indices the
  GPU snoops through ([Page tables](../../drivers/intelgpu/README.md#page-tables)), so the port
  gives every use, write-combined, scan-out and incoherent write-back alike, the cached coherent
  index. Compressed memory, scan-out or not, takes the coherent compressed index the capset names
  (`compressed_pat`, 16) in place of Mesa's non-coherent 9 and 11; where the capset names none,
  the port turns compression off as `INTEL_DEBUG=noccs` does
  ([Compression](../../drivers/intelgpu/README.md#compression)).
- Mesa is built with assertions on. ANV's check of whether an image's view formats allow
  compression passes isl a view format ANV cannot use, which isl asserts against, where the rest
  of ANV skips one; ANGLE lists such a format for some of Chromium's shared images. The port skips
  it there too, so the image is not compressed, as a build without assertions decides; Chromium's
  GPU process runs on the XPS 13 with compression offered since (2026-12-02).
- P010, the format 10-bit video decodes into, can be sampled through a YCbCr conversion, as NV12
  can, which Chromium's GPU process needs for a frame [Intel's media
  driver](../media-driver/README.md) decoded. Upstream offers P010 only to Vulkan Video. Its planes
  are sampled as R16 and R16G16, and Mesa's conversion takes the range from its 10 bits.
- From Xe2 compression is the memory's, by the PAT index it is bound with, and its metadata is in
  flat CCS rather than in planes of the image. ANV accepts a compressed modifier
  (`I915_FORMAT_MOD_4_TILED_LNL_CCS`) for NV12 and P010 as well, as Chromium's GPU process
  imports a frame [Intel's media driver](../media-driver/README.md#memory) decoded, and
  compresses such an image plane by plane, as it does an image of one plane. Upstream refuses
  compressed modifiers for multi-planar formats and keeps multi-planar images uncompressed, for
  a sampler bug in the clear state that Xe2's CCS no longer has.
- An image made with a compressed modifier on Xe2 stays compressed whatever views its flags
  allow. Upstream turns compression off where a view's format might not support it, which the
  modifier forbids, so it asserts, relying on the format query to have refused those flags. ANGLE
  queries the YCbCr import of a decoded frame without `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`, then
  creates it with that flag and no format list, which aborted Chromium's GPU process on the
  XPS 13 at the first compressed frame (2026-12-02). Memory dedicated to such an image is bound
  compressed by the modifier alone, and Xe2 decompresses whatever format a surface reads it in
  (Bspec 58797). The format query still refuses those flags with a compressed modifier, and a view
  of such an image must be in a format that supports compression, as the formats of NV12's and
  P010's planes do.
- Ray tracing and the compiler for Gfx8 and older (ELK) are left out.

The layer is built a second time on its own, as `libintel_virtio.so`, for
[Intel's media driver](../media-driver/README.md#the-intel-virtio-layer). It exports only the
layer's entry points, `intel_virtio_*` and `is_intel_virtio_fd`, and keeps the rest it links,
Mesa's utilities and vdrm among them, to itself.

ANV presents as RADV does, through [the display backend](#presenting) and into
[windows](#windows), in the layouts the Intel driver scans out, compressed Tile4 first where it
offers compression ([Presenting from the
GPU](../../drivers/intelgpu/README.md#presenting-from-the-gpu)). Presenting works on the XPS 13
with compression offered (2026-12-02).

## Honeykrisp

Honeykrisp runs above Mesa's Asahi virtio layer (`src/asahi/lib/agx_device_virtio.c`) and the same
`vdrm` transport as RADV, speaking Mesa's own native context for Apple's GPUs as it is
([gpu.md](../../drivers/gpu.md#the-apple-native-context)). What the port changes:

- [hk_desktop.c](hk_desktop.c) replaces the DRM enumeration, as RADV's and ANV's do, with one device
  whose node names no file. What Honeykrisp opens for the node is an eventfd. The layer connects
  through `libgpu`, and a machine without an Apple GPU reports no device.
- Buffers, their mappings and the descriptors standing for them go through `vdrm` where upstream asks
  DRM of a file descriptor. So do syncobjs, which [vdrm_desktop.c](vdrm_desktop.c) keeps in the process.
- A submission is not waited for on its own timeline. The service runs a timeline's in order, and
  Honeykrisp has the first command of each wait for everything before it.
- The driver counts work that could not finish in the memory it shares with the context, which upstream
  does not read. The port does when Vulkan asks for a device's status, and reports the device lost.
- An image on imported memory is not mapped, which the GPU's driver refuses, so the copies between it and
  the processor's memory that Vulkan offers are not for it.
- A build with assertions does not disassemble each shader into `/dev/null` to test the disassembler,
  since a sandboxed program has no such file.
- There is no `VK_EXT_physical_device_drm` and no `VK_EXT_map_memory_placed`.

It presents as RADV does, through [the display backend](#presenting) and into [windows](#windows), in
linear images alone, the only layout the Mac's display takes.

On a 16-inch MacBook Pro with an M1 Pro, on 2027-01-01, a production build ran `vkspeed 500` five times on
"Apple M1 Pro (G13S C0)", Vulkan 1.4.363: 3600 to 6100 of its light frames and 173 to 176 of its heavy ones
a second. The processor read and wrote the GPU's memory at 25 to 26 GB/s
([guests.md](../../kernel/guests.md#aarch64) has what that depends on).

## radeonsi

radeonsi is built in the same configuration as RADV, for its Gallium VA frontend alone: no
OpenGL, EGL or GBM. [drivers/video.md](../../drivers/video.md#radeonsi-with-graphics-and-compute)
says why it is built with graphics and compute rather than for video alone. Mesa builds every
codec it has (`-Dvideo-codecs=all`), the patented ones too, for RADV's Vulkan Video as well; see
[Codecs](../../drivers/video.md#codecs). The VA frontend is compiled against
[libva](../libva/README.md)'s headers, from the submodule as a subproject giving them alone, with
the version header the system's libva is built with.

- Built without LLVM, radeonsi compiles every shader with ACO, to a raw binary. Its shader linker,
  `ac_rtld.c`, reads the ELF objects LLVM compiles to with libelf, which Mesa requires for
  radeonsi; the port drops the requirement and gives the linker
  [stubs](ac_rtld_none.c) that refuse an ELF object, saying so, rather than porting a libelf.
- radeonsi reaches the GPU through `amdgpu_virtio` and the same [vdrm_desktop.c](vdrm_desktop.c)
  as RADV, with no file descriptor. The pipe loader takes -1 for that GPU, which radeonsi
  serves, as a platform device, since it has no DRM device to read a PCI identity from, and
  radeonsi takes it down the path it takes on Linux for `AMD_FORCE_VPIPE`.
- The VA frontend makes its screen that way for a display of `VA_DISPLAY_DESKTOP`, which
  [vaGetDisplayDesktop](../libva/va_desktop.c) gives.

Mesa builds the frontend and radeonsi into `libgallium_drv_video.so`, installed as
`radeonsi_drv_video.so`, the name libva looks for. Stripped, it is 19.2 MB: like RADV, it links
its own ACO and NIR.

A process using both VA-API and Vulkan, such as Chromium's GPU process would, holds two
contexts on the GPU, one for each driver, whose syncobjs cannot wait for each other; see
[drivers/video.md](../../drivers/video.md#gaps-this-exposes).

## Presenting

[wsi_display_desktop.c](wsi_display_desktop.c) replaces Mesa's `wsi_common_display.c`,
which drives Linux KMS, as the drivers' `VK_KHR_display`. That platform, rather than one of
DesktopOS's own, because the Khronos loader creates surfaces itself for the platforms it
knows and routes any other instance-level function as if it took a physical device; of those
platforms, `VK_KHR_display` is the one where a program takes a display with no window
system. Presenting through the standard API means Graphite and other Vulkan programs need
no DesktopOS-specific code to present. It offers `display/0` when the display has a GPU
(`desktop_gpu_open_display`): a `VkDisplayKHR` for each lit output, named by its
connector and listed again each time a program asks for the displays, each in the one mode it
is lit at with a plane of its own, `B8G8R8A8` formats and `A2R10G10B10_UNORM_PACK32`, which the
compositor composes a wide output in ([color](../../services/color.md#composition)), and
FIFO presentation. A swapchain
presents on the output its surface's mode belongs to. Swapchain images are frame buffer memory made through Mesa's DRM image
path with the DRM format modifiers the display's GPU lists in its capabilities, then
`DRM_FORMAT_MOD_LINEAR`; RADV takes the first in its own order of preference, which on
the laptop is the AMD driver's compressed layout, GFX9's `64K_S_X` with DCC (see the driver's
[notes on compressed surfaces](../../drivers/amdgpu/README.md#compressed-surfaces)); ANV's
are the Intel driver's compressed Tile4 (`I915_FORMAT_MOD_4_TILED_LNL_CCS`), whose metadata is in
flat CCS rather than a plane of the image, where the driver offers compression, and Tile4
otherwise. RADV draws
with metadata of its own and copies it into the shape the display reads as the image moves to the
present layout, which every present must come from.
Images are exported by `vkGetMemoryFdKHR` as the descriptor libgpu gives in place of a
dma-buf; `vdrm`'s `bo_export_dmabuf` makes it. The backend imports each through the
display's GPU, since the driver drew it through the `gpu` device, which cannot present (see
[GPU devices](../../drivers/gpu.md#gpu-devices)), and each present names the image's modifier and,
for a layout with compression metadata, where the image's second plane, the metadata the display
reads, starts and its pitch. `vkQueuePresentKHR` queues
the image and returns. The swapchain's present thread takes queued images in order. It waits
on the CPU for the fence Mesa's WSI signals behind each frame's rendering, since nothing here
waits for a buffer implicitly. Then it presents the image and waits until it is on the
screen. An image is free again once another has replaced it on the screen, and an acquire
waits for that, so the WSI asks for at least three images; the semaphore and fence an acquire
signals hold a dummy sync, which is already signaled. Mesa's runtime takes every sync a
submission or a wait for several waits on to be of the device's one sync type, when it has only
one, so [mesa-port.py](../../tools/mesa-port.py) has it check each: a submission waiting for an
acquired image and for anything else, such as a sync file ANGLE imported, otherwise handed the
dummy to the syncobj's wait, which stops on an assertion. `vkWaitForPresentKHR` waits for a
present to reach the screen, which the present thread records, not only for its rendering.
Under Venus the same backend presents through VirtioGpu, whose only layout is linear. The
swapchain's images must be exportable, which needs a host that can export Venus memory, as
[UTM 5.0.9](../../tools/utm/README.md#scanout-of-venus-memory) can, in a layout it names
(`VK_EXT_image_drm_format_modifier`), which RADV on a Linux host with Mesa 26.2 lacks before GFX9.
Without it there is no display to present to. RADV would otherwise open its device's
primary node as the KMS master when `VK_KHR_display` is enabled; the port's device has no
nodes, so the patch in [mesa-port.py](../../tools/mesa-port.py) skips that.
[vkpresent](../../apps/vulkan/vkpresent.cpp) checks it: on the laptop on 2026-09-29, in the
suite's run, it presented 120 frames at 1920x1080 in 1989 ms, 16.6 to 16.7 ms apart after
the first, one a frame at 60 Hz. On 2026-10-22, in the aarch64 suite's run on UTM 5.0.8
(TCG, M1 Pro, MoltenVK), it presented 120 frames at 2560x1920 in 518 ms, 3.3 to 6.1 ms
apart after the first: VirtioGpu's presents complete when the host has the blob, not at a
refresh, so nothing paces them.

## Windows

[wsi_window_desktop.c](wsi_window_desktop.c) adds `VK_DESKTOP_window_surface`, DesktopOS's
own platform, so a Vulkan program presents into a window as one on Wayland presents into a
surface. The extension is declared in [vulkan_desktop.h](../../user-include/vulkan/vulkan_desktop.h)
rather than the Khronos registry, with private numbers: [mesa-port.py](../../tools/mesa-port.py)
adds it to the registry Mesa generates its entry points and extension tables from, defines
`VK_USE_PLATFORM_DESKTOP` with the header forced into everything built with it, gives the WSI
an interface for the platform, and has RADV, ANV and Honeykrisp advertise it. A surface opens the GPU
over the protocol its driver speaks, the amdgpu native protocol for RADV, the xe native context for ANV
and Asahi's for Honeykrisp, to learn the layouts it can scan out. Venus does not advertise it, since VirtioGpu does not attach
memory to the compositor's context. The loader needs it too; see
[the loader port](../vulkan-loader/README.md).

`vkCreateWindowSurfaceDESKTOP` takes a channel to the window, which the application gets from
`window::Window::connect` and keeps, unused, until it destroys the surface. Each driver's
surface makes its own connection through it, and each swapchain another through the surface's,
with [`<window/surface.h>`](../../user-include/window/surface.h)'s blocking calls. The surface
reports the window's size in pixels as its only extent, three to four images, `B8G8R8A8`
formats and `A2R10G10B10_UNORM_PACK32`, a swapchain in which attaches its images as `xrgb2101010`
([ten bits](../../services/color.md#window-buffers-in-ten-bits)), in sRGB, or with `VK_EXT_swapchain_colorspace` enabled also in Display P3, BT.709 and
Adobe RGB, and Display P3's and BT.709's primaries linear, and in ten bits `HDR10_ST2084` and
`HDR10_HLG`, which a swapchain says through `desktop_window_surface_set_color`
before its first commit ([window colors](../../services/windows.md#window-colors)), and again before
the first whose `VK_EXT_hdr_metadata` gives another peak, or in `PASS_THROUGH_EXT`, with which the
application says it instead ([Vulkan](../../services/color.md#vulkan)); FIFO
presentation; and opaque or premultiplied composite alpha: a swapchain made with
premultiplied alpha attaches its images as `argb8888`, which the compositor blends over what is
beneath the window ([translucent windows](../../services/windows.md#translucent-windows)), and
refuses `A2R10G10B10_UNORM_PACK32`, whose two bits of alpha would band.
Swapchain images are made as the display backend's are, in the
GPU's scan-out layouts or linear, exported, and attached to the window as its buffers, each with
the memory planes its layout has after the pixels
([Buffers drawn on a GPU](../../services/windows.md#buffers-drawn-on-a-gpu)). The present thread
waits for each frame's rendering on the CPU, commits the image with the regions
`VK_KHR_incremental_present` says changed as its damage (all of it for the swapchain's first
commit), and waits for the compositor's answer, which comes once it has drawn the frame for the screen and frees the image the frame
replaced ([Backends](../../services/windows.md#backends)). A commit refused because the window's
configuration changed since the swapchain was made puts the swapchain out of date, and a
swapchain made for a size the window no longer has starts out of date, so the application
makes another at the new size. Closing a swapchain's connection releases its buffers once
nothing shows them.

The surface offers `VK_EXT_present_timing` where the driver offers it, which needs the driver's
timestamps calibrated against `CLOCK_MONOTONIC`, the compositor's clock: ANV does, and RADV leaves
it out on Raven's family, Picasso among them, so not on the GPUs the
[AMD GPU driver](../../drivers/amdgpu/README.md) serves. A swapchain's refresh duration is
the window's output's fastest rate's period, its interval the same at a fixed rate and
`UINT64_MAX` with variable refresh, and both zero where the output reports no rate (the
configuration's `refresh_millihertz` and `slowest_refresh_millihertz`); another rate is another
configuration, which puts the swapchain out of date. A present at an absolute or relative time
commits with that time as its target, which the compositor holds the commit for, at the first
refresh at or after it or the nearest one. A present's first-pixel-out time is when the compositor
saw it reach the screen, which comes with the answer to the commit after it, so the last present's
record completes only once another follows; one that was not shown, as in a window off the screen,
gets a time of zero ([Showing a frame at a time](../../services/windows.md#showing-a-frame-at-a-time)).

[vkwindow](../../apps/vulkan/vkwindow.cpp) presents through it, and has run on the laptop. Where the
device offers present timing, it then asks each of 120 frames to be shown two refreshes after the
one before and reports how far apart they reached the screen; no GPU here has run those yet.

## C library

Mesa reads `program_invocation_name` while creating an instance, so the C
library must set it; see [program_name.h](../../library/base/mlibc/program_name.h).
Mesa uses mlibc's C11 `<threads.h>`, which upstream trusts only on Android. Mesa's own
fallback declares its own types and constants but links mlibc's functions, whose numbering
differs: its plain mutex is mlibc's recursive one, and `thrd_busy` and `thrd_error` are
swapped.

Mesa's own locks, `simple_mtx` and the `util_queue` fences, are built on a futex, which
upstream implements only for Linux, FreeBSD, OpenBSD and Windows.
[futex_desktop.cpp](futex_desktop.cpp) gives it DesktopOS's, so an uncontended lock
or unlock is one atomic instruction and a contended one a futex wait or wake.

libdrm and Mesa's DRM headers build their requests from `<sys/ioctl.h>`'s Linux request
encoding and take device numbers apart with `<sys/sysmacros.h>`, both of which the base
library supplies beside mlibc's headers.

## Tests

The test suite loads the library each driver manifest names, on every boot, so a driver
that cannot be loaded fails even where there is no device for it. [vkinfo](../../apps/vulkan/vkinfo.cpp)
then creates an instance and a device and waits for one fenced empty submission. With
`graphics=vulkan`, or where the amdgpu, Intel or Apple GPU driver serves a GPU, it must complete, and
otherwise it must report no device.

`useVaapi` loads the VA drivers on x86-64 for the same reason, then runs
[vainfo](../../apps/video/vainfo.cpp), which must set up decoding with each profile the driver
decodes where the amdgpu or Intel GPU driver serves a GPU, and report no driver anywhere else; see
[ports/libva](../libva/README.md#tests).
