# Mesa Venus port

Mesa is pinned to `3281a69a8bfd9f997e91c15ed0e6290cae12dd32`
(upstream `mesa-26.2.2`). Its licenses are in
[external/mesa/docs/license.rst](../../external/mesa/docs/license.rst).

The port builds the upstream Venus ICD and generated Vulkan protocol against the
DesktopOS C runtime. [mesa-port.py](../../tools/mesa-port.py) makes a build-local
hard-linked source tree and replaces only Venus's renderer backend. The pinned
submodule remains unmodified.

The DesktopOS renderer uses `libgpu.so` for Venus capset discovery, context and
blob creation, bounded mappings, command submission and completion. A submit returns
once the command is queued; its sync values are published when the driver's progress
page reports it complete, which any wait or sync read checks first. Waits block on the
progress page in slices of at most 2 ms, since a sync written by the CPU changes nothing
the driver reports. External memory and external synchronization are not advertised yet.

The resulting `libvulkan_virtio.so` and ICD manifest are installed on the system
volume. The Khronos loader opens the ICD only when an application requests
Vulkan; CPU drawing does not load it.

Mesa reads `program_invocation_name` while creating an instance, so the C
library must set it; see [program_name.h](../../library/base/mlibc/program_name.h).

[vkinfo](../../apps/vulkan/vkinfo.cpp) creates an instance and a device and waits
for one fenced empty submission. The test suite runs it on every boot: with
`graphics=vulkan` it must complete, and otherwise it must report no device. On
2026-09-26, `tools/run.py test <arch> --headless --graphics vulkan` on UTM 5.0.6
reported "Virtio-GPU Venus (Apple M1 Pro)", Vulkan 1.1, for both aarch64 and
x86_64, and the submission completed. The compositor does not
load the ICD, and no image reaches the screen.
