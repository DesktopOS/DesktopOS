# UTM graphics runtime

DesktopOS can use the QEMU and graphics libraries bundled with UTM on
macOS. It builds its own small QEMU launcher, render-server
copy and CocoaSpice viewer in the selected build directory. It does not modify the
installed application. The build-local render-server copy tracks the bundled
binary's content so an application upgrade refreshes it.

The host path uses `virtio-gpu-gl-pci` with Venus, blob resources and a 1 GiB host
memory aperture. QEMU sends display updates through a local SPICE socket. The
viewer imports CocoaSpice's IOSurface updates and presents them with Metal. A
headless run starts the same GPU and renderer but omits the viewer.

The runtime sets UTM's MoltenVK ICD, ANGLE Metal backend, framework search path and
render-server path explicitly. Startup checks the required files, a hardware
Vulkan 1.1 device and QEMU's Venus, blob-resource and host-memory properties
before the VM starts. It does not require a particular UTM version.
The guest presentation path is not ready, so `auto` and `cpu` currently use
ordinary QEMU and the existing framebuffer drivers. `vulkan` runs the host probe
and boots this runtime, which is how the guest Vulkan stack is developed; a
headless run fails unless the guest reports "Vulkan presentation is ready.",
which nothing reports yet. Once accelerated presentation is available, `auto`
will run the host probe and fall back to ordinary QEMU if it fails.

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
