# Native GPU client

`libgpu.so` is the C boundary between rendering ports and the DesktopOS GPU
service. It opens `display/0`, obtains its accelerator capability and serializes
RPC calls on a private executor. `desktop_gpu_submit` returns once the command is queued.
`desktop_gpu_completed` reads the context's progress page, sending no message, and
`desktop_gpu_wait_progress` blocks on it until a submission completes; see the
[GPU service](../../drivers/gpu.md). Contexts and resources are opaque process-local
objects. A resource's command ID is valid only in command streams submitted on
its parent context.

Mapped resources are bounded pageset views carrying the cache mode selected by
the driver. The library releases its virtual mapping before asking the driver to
revoke and recycle the aperture range. Closing a context closes its remaining
resource capabilities.

The interface contains no Vulkan or Skia types. Mesa's Venus backend owns the
translation from Vulkan allocations, submissions and synchronization to these
operations.
