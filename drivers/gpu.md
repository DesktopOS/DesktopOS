# Native GPU service

[`Display.accelerator`](display.capnp) returns a channel speaking [`Gpu`](gpu.capnp)
only when virtio-gpu negotiated VIRGL, blob resources and context initialization,
published a valid host-visible shared-memory aperture, and supplied a Venus capset.
Firmware displays and incomplete virtio devices answer `kNoCall`. `Display.frame` and
`Display.flush` remain available independently.

The service exposes context and resource capabilities. Virtio context and resource
identifiers stay inside `VirtioGpu`; clients transfer channels, metadata and completion
tokens. A fenced `submit` reply means host command processing and GPU work on the selected
timeline have completed. `present` returns after the fenced `SET_SCANOUT_BLOB` response.
Submission dependencies must be completed tokens from the same context.

Mappable host blobs receive ranges from the host-visible aperture when `map` is called.
The returned pageset covers only that range and enforces the cache mode returned by
`RESOURCE_MAP_BLOB`. Before `UNMAP_BLOB`, resource destruction or client teardown can make
the range reusable, the driver permanently revokes every mapping of the pageset. A failed
unmap leaves the range quarantined.
On cacheable mappings, clients write back dirty lines before host access and
invalidate lines after host writes are complete. They must coordinate ownership
of each affected cache line; the cache operations do not synchronize GPU work.

The control queue carries one command at a time, and a fenced `submit` holds it until the GPU
work completes. Meanwhile `Display.flush` fails with `kNotReady`, so CPU presentation stalls
behind GPU work.

QEMU on macOS hosts cannot scan out Venus blobs, so the UTM machine is used for offscreen
Vulkan only and its display comes from 2D resources. `present` is for hosts that can scan out
blobs and has not run on one.

The compositor currently runs an allocation, mapping and revocation probe when this service
is present, then continues with CPU drawing and 2D presentation. The optional
[Mesa Venus ICD](../ports/mesa/README.md) uses this service, but Vulkan rendering,
shared application images and accelerated compositor scanout are not available yet.
`--graphics=auto` therefore selects the CPU QEMU path. `--graphics=vulkan` boots the
UTM machine, where the test suite requires [vkinfo](../apps/vulkan/vkinfo.cpp) to complete a
submission.
