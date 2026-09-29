# Mesa port

Mesa is pinned to `3281a69a8bfd9f997e91c15ed0e6290cae12dd32`
(upstream `mesa-26.2.2`), and libdrm to `libdrm-2.4.134`. Their licenses are in
[external/mesa/docs/license.rst](../../external/mesa/docs/license.rst) and at the top of
each libdrm source file.

The port builds two Vulkan drivers against the DesktopOS C runtime, both over the
[native GPU service](../../drivers/gpu.md) through `libgpu.so`:

- **Venus** (`libvulkan_virtio.so`), on both architectures, for the virtio-gpu device
  of a virtual machine.
- **RADV** (`libvulkan_radeon.so`) with the ACO compiler, on x86-64 only, for the AMD
  GPU the [amdgpu driver](../../drivers/amdgpu/README.md) serves.

[mesa-port.py](../../tools/mesa-port.py) makes a build-local hard-linked source tree,
replaces the transport backends and patches the few places the C library differs, then
builds both drivers in one Meson configuration. The pinned submodules remain unmodified.
The drivers are installed with their manifests under `/Desktop/Libraries`, stripped, with
their debug data in `.dbg` files beside them in the build directory. The Khronos loader
opens a driver only when an application requests Vulkan; CPU drawing does not load one.

The port names its host system `managarm`, whose C library headers mlibc's are, so Mesa
and libdrm treat it as a system with DRM. libdrm is built as Mesa's own subproject from
the submodule and linked into the drivers, which are its only users.

Building RADV needs the host's `glslangValidator` for its BVH and radix-sort shaders
(`brew install glslang`); Meson says so if it is missing.

## Venus

[vn_renderer_desktop.c](vn_renderer_desktop.c) replaces Venus's renderer backend. It uses
`libgpu.so` for Venus capset discovery, context and blob creation, bounded mappings,
command submission and completion. A submit returns once the command is queued; its sync
values are published when the driver's progress page reports it complete, which any wait
or sync read checks first. Waits block on the progress page in slices of at most 2 ms,
since a sync written by the CPU changes nothing the driver reports. External memory and
external synchronization are not advertised yet.

On 2026-09-26, `tools/run.py test <arch> --headless --graphics vulkan` on UTM 5.0.6
reported "Virtio-GPU Venus (Apple M1 Pro)", Vulkan 1.1, for both aarch64 and x86_64, and
the submission completed. The compositor does not load the ICD, and no image reaches the
screen.

## RADV

RADV and Mesa's `amdgpu_virtio` layer run unmodified above `vdrm`, the transport of the
amdgpu native-context protocol; [gpu-proposal.md](../../drivers/gpu-proposal.md)
describes the design.

- [vdrm_desktop.c](vdrm_desktop.c) replaces vdrm's virtio-gpu and vtest backends. Commands
  are submitted on a `libgpu` context's timelines: timeline 0 for those the service
  answers at once, and the timeline numbered like the ring for a `CS_SUBMIT`. The
  response memory is the context's first blob. A buffer is made by running its
  `GEM_NEW` and then creating the blob it names. `vdrm_bo_unmap`, which the port adds,
  undoes a mapping through `libgpu`, since amdvgpu would otherwise `munmap` a region
  `libgpu` owns.
- The same file keeps DRM syncobjs in the process as chains of points, binary syncobjs as
  point 0, each point waiting for the submissions still running. It offers everything
  the Vulkan runtime's syncobj type uses, including timelines and `WAIT_AVAILABLE`, but no
  file descriptors, so nothing is imported or exported. The service queues a submission
  only once its dependencies have completed, so a submission first waits in the process
  for the syncobjs it waits on. Those on its own ring are not waited for, since a ring
  runs its work in order. The runtime submits only once every wait has been submitted,
  so that wait is for the GPU alone, but it holds vdrm's submission lock meanwhile.
- [radv_desktop.c](radv_desktop.c) replaces RADV's DRM enumeration. It opens the first GPU
  speaking the native-context protocol, and makes the physical device down the path
  RADV takes for `AMD_FORCE_VPIPE`, with no file descriptor. A machine without such a
  GPU reports no device.

ACO's one thread-local variable becomes a thread-specific key, since the Loader cannot
give a library opened by a running process thread-local storage (see
[library/loader.md](../../library/loader.md#limitations)).

The TestSuite's vkinfo and Graphite checks expect a device wherever the amdgpu driver
serves one. On 2026-09-29, the production build of 5fc03371 netbooted on the HP EliteBook
745 G6 (Picasso) passed both: vkinfo's fenced submission completed on "AMD Radeon Vega 8
Graphics (RADV RAVEN)", and Graphite drew and read back its frames there (the first in
201 ms, including shader compilation, the next in 1.3 ms).

## C library

Mesa reads `program_invocation_name` while creating an instance, so the C
library must set it; see [program_name.h](../../library/base/mlibc/program_name.h).
Mesa uses mlibc's C11 `<threads.h>`, which upstream trusts only on Android. Mesa's own
fallback declares its own types and constants but links mlibc's functions, whose numbering
differs: its plain mutex is mlibc's recursive one, and `thrd_busy` and `thrd_error` are
swapped.

Mesa has no futex for this system, so its `simple_mtx` wraps a C11 mutex. mlibc's
`mtx_lock` fails at once, without blocking, when its caller already holds the mutex, and
Mesa ignores the result, so a second acquisition would carry on unlocked and its unlock
would release the first holder's lock. The port makes a failed lock abort instead, and
each lock records where it was last taken and released. The abort, and a failed
held-lock check, print those places to standard error.
libdrm and Mesa's DRM headers build their requests from `<sys/ioctl.h>`'s Linux request
encoding and take device numbers apart with `<sys/sysmacros.h>`, both of which the base
library supplies beside mlibc's headers.

## Tests

The test suite loads the library each driver manifest names, on every boot, so a driver
that cannot be loaded fails even where there is no device for it. [vkinfo](../../apps/vulkan/vkinfo.cpp)
then creates an instance and a device and waits for one fenced empty submission. With
`graphics=vulkan`, or where the amdgpu driver serves a GPU, it must complete, and
otherwise it must report no device.
