# UTM graphics runtime

DesktopOS can use the QEMU and graphics libraries bundled with UTM on
macOS. It builds its own small QEMU launcher, render-server
copy and CocoaSpice viewer in the selected build directory. It does not modify the
installed application. The build-local render-server copy tracks the bundled
binary's content so an application upgrade refreshes it.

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
QEMU on macOS cannot scan out a Vulkan image, so this runtime is for offscreen
Vulkan work: the guest still draws the screen with the CPU and 2D commands.
`auto` and `cpu` use ordinary QEMU and the existing framebuffer drivers.
`vulkan` runs the host probe and boots this runtime, where the test suite
requires a working Vulkan device. GPU presentation is planned for hosts that can
scan out blobs, such as Linux with an AMD GPU.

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
UTM display until GL readback is available.
