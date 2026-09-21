# UTM graphics runtime

`tools/run.py --graphics=auto` can use the QEMU and graphics libraries bundled
with UTM 5.0.5 on macOS. DesktopOS builds its own small QEMU launcher, render-server
copy and CocoaSpice viewer in the selected build directory. It does not modify the
installed application.

The host path uses `virtio-gpu-gl-pci` with Venus, blob resources and a 1 GiB host
memory aperture. QEMU sends display updates through a local SPICE socket. The
viewer imports CocoaSpice's IOSurface updates and presents them with Metal. A
headless run starts the same GPU and renderer but omits the viewer.

The runtime sets UTM's MoltenVK ICD, ANGLE Metal backend, framework search path and
render-server path explicitly. Startup validates the UTM version, required files,
a hardware Vulkan 1.1 device and the QEMU Venus property before the VM starts.
`auto` returns to the ordinary QEMU configuration when that probe fails. `cpu`
always uses ordinary QEMU and the existing framebuffer drivers. `vulkan` reports a
host failure and rejects a guest boot that does not report successful accelerated
presentation.

The accelerated QEMU device remains compatible with the existing virtio-gpu 2D
driver, so the CPU desktop can boot and scan out while the guest Vulkan stack is
unavailable. The UTM path currently requires the installed 5.0.5 bundle at
`/Applications/UTM.app`; `--utm` can select another location containing that exact
version.
