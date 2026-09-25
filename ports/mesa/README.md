# Mesa Venus port

Mesa is pinned to `3281a69a8bfd9f997e91c15ed0e6290cae12dd32`
(upstream `mesa-26.2.2`). Its licenses are in
[external/mesa/docs/license.rst](../../external/mesa/docs/license.rst).

The port builds the upstream Venus ICD and generated Vulkan protocol against the
DesktopOS C runtime. [mesa-port.py](../../tools/mesa-port.py) makes a build-local
hard-linked source tree and replaces only Venus's renderer backend. The pinned
submodule remains unmodified.

The DesktopOS renderer uses `libgpu.so` for Venus capset discovery, context and
blob creation, bounded mappings, command submission and completion. Submissions
are serialized in this version, so a successful submit has completed before its
timeline values are published. External memory and external synchronization are
not advertised yet.

The resulting `libvulkan_virtio.so` and ICD manifest are installed on the system
volume. The Khronos loader opens the ICD only when an application requests
Vulkan; CPU drawing does not load it.

This port has not passed a guest Vulkan instance smoke test. On the UTM 5.0.5
runtime, aarch64 command submission reached host MoltenVK instance creation, but
the guest did not receive the Venus reply. UTM 5.0.6 passed host capability
probes and CPU guest boots; the guest Vulkan instance has not been retested on
that version. The compositor does not load the ICD during startup. GPU drawing
and scanout require the transport issue to be resolved and the image sharing
and presentation contracts to be implemented.
