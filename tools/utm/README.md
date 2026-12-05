# UTM graphics runtime

DesktopOS can use the QEMU and graphics libraries bundled with UTM on
macOS. It builds its own small QEMU launcher, with a library the launcher links
([A crashed render worker](#a-crashed-render-worker)), a render-server copy and a
CocoaSpice viewer in the selected build directory. It does not modify the
installed application. The build-local render-server copy tracks the bundled
binary's content so an application upgrade refreshes it.
A release's virtual machine for UTM.app itself is written by
[utm_bundle.py](../utm_bundle.py).

The host path uses `virtio-gpu-gl-pci` with Venus, blob resources and a 1 GB host
memory aperture. QEMU sends display updates through a local SPICE socket. The
viewer imports CocoaSpice's IOSurface updates and presents them with Metal. A
headless run starts the same GPU and renderer but omits the viewer.

With an absolute tablet, the viewer maps the host pointer to guest coordinates.
For games, pass `--relative-pointer` to `tools/run.py` to select a relative mouse.
In SPICE server cursor mode, a click in the viewer captures the host pointer and
subsequent movement sends relative deltas, retaining fractional host motion.
**Control+Option+G** releases the host pointer and held input. Losing window focus,
disconnecting input or quitting also releases it. The activation click is consumed;
click again to send a button to the guest. These are macOS event deltas, not a
guarantee of unaccelerated physical mouse counts. Guest **Super+Escape** releases
[application capture](../../services/windows.md#relative-pointer-capture) separately;
it does not release the host viewer's grab.

The runtime sets UTM's MoltenVK ICD, ANGLE Metal backend, framework search path and
render-server path explicitly. Startup checks the required files, a hardware
Vulkan 1.1 device and QEMU's Venus, blob-resource and host-memory properties
before the VM starts. It does not require a particular UTM version.
The guest draws its desktop with the CPU and 2D commands here; a Vulkan program can
also take the screen through `VK_KHR_display` (see
[Scanout of Venus memory](#scanout-of-venus-memory)). `auto` and `cpu` use ordinary
QEMU and the existing framebuffer drivers. `vulkan` runs the host probe and boots this
runtime, where the test suite requires a working Vulkan device and that Vulkan
programs present.

The accelerated QEMU device remains compatible with the existing virtio-gpu 2D
driver, so the CPU desktop can boot and scan out while the guest Vulkan stack is
unavailable. The default bundle is `/Applications/UTM.app`; `--utm` can select
another location.

On 2026-09-25, the installed UTM 5.0.6 bundle passed the host Vulkan and QEMU
property probes for aarch64 and x86_64. Both production guests reached the
desktop with the virtio GPU and CPU drawing through that runtime. The CocoaSpice
viewer displayed the aarch64 desktop. These checks verify host presentation of
CPU-rendered frames, not guest Vulkan drawing or GPU image scanout.
QMP `screendump` returned a black frame on that UTM GL display, while the
ordinary CPU QEMU path produced a nonblack frame; use the viewer to inspect the
UTM display until GL readback is available. `tools/drive.py --graphics vulkan`
boots this runtime for a script of keys and waits, and fails its screenshot steps
for that reason.

## Scanout of Venus memory

A Venus program presents on this machine as one on RADV does on the laptop: Mesa's
`VK_KHR_display` makes each swapchain image exportable, exports it through the
[Venus ICD](../../ports/mesa/README.md#venus), adopts it through the display's accelerator
and presents it; VirtioGpu then sends `SET_SCANOUT_BLOB` and `RESOURCE_FLUSH` (see
[the GPU service](../../drivers/gpu.md)). It needs two things of the host, which UTM
5.0.8 has.

Its virglrenderer (utmapp/virglrenderer `451505ad`) emulates
`VK_EXT_external_memory_dma_buf`, `VK_KHR_external_memory_fd` and
`VK_EXT_image_drm_format_modifier`, linear only, for a host Vulkan driver that has
`VK_EXT_external_memory_host`, which MoltenVK does for its device-local memory types.
Host-visible memory, and any allocation the guest asks to export, is POSIX shared memory
imported into the host driver. A `SET_SCANOUT_BLOB` naming such a blob reaches
`virgl_renderer_create_handle_for_scanout`, which wraps that memory as a linear Metal
texture, and UTM's QEMU (`v10.0.12-utm`) hands the texture to the SPICE GL display. An
older UTM emulates no dma-buf export, so the swapchain's images cannot be made; that case
has not been tried.

On 2026-10-22 the aarch64 suite with `--graphics vulkan` passed with `vkpresent` and
`graphitepresent` presenting every frame. The host accepted each blob for scanout, since a
refusal fails the present, but a headless run cannot read the screen back (see above), so
what the frames looked like was not checked there.

The bundle also ships Mesa's KosmicKrisp Vulkan driver
(`Resources/vulkan/icd.d/kosmickrisp_mesa_icd.json`). On 2026-10-22, with UTM 5.0.8
on an M1 Pro running macOS 27, the aarch64 suite with `--graphics vulkan` passed on
MoltenVK. With `VK_DRIVER_FILES` pointed at KosmicKrisp, the host render worker
aborted inside Apple's AGX driver as KosmicKrisp opened the Graphite suite's first
render pass, and the guest waited for an answer that never came (see
[A crashed render worker](#a-crashed-render-worker)). The runtime therefore uses MoltenVK.

## A crashed render worker

The host ends a Venus context whose commands it cannot carry out, as when MoltenVK cannot
compile a shader: the render worker serving the context exits, and Venus in the guest aborts
the program that made it. virglrenderer, in QEMU's process, then retires the context's
outstanding fences once it sees the worker's socket closed, so that QEMU answers the guest's
fenced commands for the context. It looks for the closing by polling the socket with no events
requested, which on macOS never reports the hangup. The launcher therefore links
[hangup.c](hangup.c), which replaces `poll` for the libraries QEMU loads: a descriptor polled
with no events is polled for input instead, and only its hangup and error bits are reported.
While it has data waiting to be read, as the socket does while a reply waits for QEMU's main
thread, it is polled again every 10 ms instead, so a worker that exits then is still seen.

Without it, each ended context kept its fenced commands unanswered for the rest of the run, and
with them the control-queue slots VirtioGpu keeps for fenced commands. On 2026-11-03, with UTM
5.0.8 on an Apple M4 and the aarch64 production images, every Vulkan program after the sixth
ended context waited forever at its first submission. With the library, a run of
[Dawn's end-to-end tests](https://github.com/desktopos/DesktopOS-Ports/blob/master/dawn/README.md) that ended ten contexts this
way (`tools/drive.py run aarch64 --graphics vulkan`) finished, and the tests after them passed.
On 2026-11-04 the whole of Dawn's suite, 10,291 tests in one boot in which 129 test processes
aborted, ran to the end.
