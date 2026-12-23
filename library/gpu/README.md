# Native GPU client

`libgpu.so` is the C boundary between rendering ports and the DesktopOS GPU
service. `desktop_gpu_open` takes the protocol its caller speaks and opens the first
`gpu` device speaking it, which needs `devices:gpu`; see
[GPU devices](../../drivers/gpu.md#gpu-devices). Calls may be
made from any thread. Each `desktop_gpu` has one executor for its RPCs, driven by
whichever thread is making a call while no other thread is, so a call nothing else
contends with runs on its own thread with no hand-off. A call made while another
thread drives is queued to that driver, which runs it alongside its own, and the
calling thread waits for its answer alone; calls from different threads are in flight
together. When the driver's own call ends with others outstanding, one of their
threads takes over. Calls from one thread stay in order.

The alternative, a thread of its own running the executor, measured about twice as
slow for single-threaded clients under TCG, since every call then costs two extra
thread wakeups: on 2026-09-26, 20 queued frames of the
[Graphite test](../../apps/testsuite/graphite.cpp) took 71 ms that way and 38 ms this
way (`tools/run.py test aarch64 --headless --graphics vulkan`, UTM 5.0.6).

`desktop_gpu_power_report` gives a driver's account of what is powered and how it is clocked, as
a few lines of text for a person, which [gpupower](../../apps/power/gpupower.cpp) prints; a driver
with nothing to report gives none. `desktop_gpu_power_sample` gives the same driver's clocks and
load as numbers, with counts of what each of its rings has done since it started, which
`gpupower watch` samples ten times a second and differences; see the
[AMD](../../drivers/amdgpu/README.md#watching-the-gpu) and
[Intel](../../drivers/intelgpu/README.md#watching-the-gpu) drivers.

`desktop_gpu_submit` returns once the command is queued.
`desktop_gpu_completed` reads the context's progress page, sending no message, and
`desktop_gpu_wait_progress` blocks on it until a submission completes; see the
[GPU service](../../drivers/gpu.md). Contexts and resources are opaque process-local
objects. A resource's command ID is valid only in command streams submitted on
its parent context.

`desktop_gpu_resource_export` gives a descriptor standing for a resource, as a dma-buf
descriptor stands for a buffer on Linux: a channel to it from `GpuResource.share`,
held as a [handle descriptor](../../services/files.md#libc-descriptors-and-concurrency).
`desktop_gpu_resource_import` opens a resource from one through any connection to the
same driver, with `Gpu.adopt`, so the import can do what that connection's resources can;
destroying the import closes only its channel. Every driver shares resources this way.
`desktop_gpu_resource_attach` opens one from such a descriptor as a resource of a context,
with `GpuContext.attach`, so its command ID names it in that context's command streams,
where the driver allows it, as the AMD and Intel drivers do; see [Sharing memory between contexts](../../drivers/gpu.md#sharing-memory-between-contexts).
With those drivers a descriptor keeps the memory after the resource or its context is destroyed, and
can still be attached; closing the last descriptor and import lets it go.
`desktop_gpu_resource_size` is a resource's size as its driver gives it, which is what a
caller checks a layout against. `desktop_gpu_resource_pages` gives the
pageset behind a mappable resource as a handle the caller owns, with its size and cache mode,
without mapping it: this is how the compositor hands a client memory the GPU also samples
(see [shared images](../drawing/README.md#shared-images)). The driver revokes the pageset
when the resource is destroyed, so the resource has to outlive every mapping of it.
`desktop_gpu_open_display` opens the GPU of `display/0` whatever it speaks, as that
display's accelerator, which needs `devices:display`, and `desktop_gpu_display_outputs`
lists that display's lit outputs as they are when asked: each one's identifier, connector name
and the mode it is lit at, which is what window-system code presenting there needs.

`desktop_gpu_resource_present` shows a resource on one of those outputs, which the
presentation names, if it was made or imported through `desktop_gpu_open_display`'s
connection: a `gpu` device's resources cannot be presented. It
returns the timeline its completion is on: zero when the resource is already on the
screen, as VirtioGpu's is, and otherwise one `desktop_gpu_completed` reports, as the
AMD driver's flips are. With `DESKTOP_GPU_PRESENT_WAIT` it returns only once the
resource is on the screen, for a caller that cannot read the progress page of the context
that made it, as with an import. The presentation names the resource's layout as a DRM
format modifier: linear, which every presenting GPU takes, or one of the
`present_modifiers` its capabilities list, as the AMD driver's GFX9 tiled layouts and the Intel
driver's Tile4 layouts are. A layout whose compression metadata the display reads from the
resource, as the AMD driver's DCC layout's is, also names where that metadata is and its pitch:
the modifier's second plane. The Intel driver's compressed Tile4 has none, its metadata being in
flat CCS outside the resource.

Mapped resources are bounded pageset views carrying the cache mode selected by
the driver. The library releases its virtual mapping before asking the driver to
revoke and recycle the aperture range. Closing a context destroys its remaining
resources.

The interface contains no Vulkan or Skia types. Mesa's Venus backend and RADV's transport own
the translation from Vulkan allocations, submissions and synchronization to these
operations.

## Sync files

`desktop_gpu_sync_file_export` gives a sync file for submissions of a context: a
descriptor that becomes readable once each has completed, as a Linux `sync_file` does once
its fence has signaled. It is a [handle descriptor](../../services/files.md#handle-descriptors)
holding one end of an event pair, with only the rights to watch it and pass it on, so `poll`
and epoll watch it, `dup` shares it, and it can be passed to another process, whose
holders cannot signal it. The library keeps the other end and the submissions, and a
thread of its own for each context with sync files waiting, started with the first, waits
on the progress page and sets the readable bit on each as its submissions complete, then
closes its end. A lost context's submissions count as completed, and destroying a context
makes every sync file it made readable, so nothing waits on one forever. One for
submissions already completed, or none, is readable at once.

`desktop_gpu_sync_file_submissions` turns a sync file the context made back into its
submissions while it is still waiting, so a client can order its own later work after them
as it orders work on one timeline, rather than wait on the processor; for any other sync
file, such as another context's or another process's, it says so, and the caller waits for
its readiness instead. This is how Mesa's RADV takes and gives Vulkan's `SYNC_FD` semaphores
and fences ([the port](../../ports/mesa/README.md#radv)), which lets two Vulkan devices of one
process, such as ANGLE's and Dawn's in Chromium's GPU process, order their work on an image
they share without waiting on the processor. Venus makes none.

The thread waits for progress in slices of at most 100 ms, since destroying a context
wakes it without changing the word it waits on, which a thread about to wait would miss.
Only the readable bit and the other end's closing are set: a sync file reports no error,
unlike Linux's, and none ever stops being readable. The suite's `GPU sync files`
([gpu.cpp](../../apps/testsuite/gpu.cpp)) checks them on whichever GPU libgpu opens, without
submitting anything: one readable at once, one waiting for a completion its context never
reaches until the context is destroyed, its submissions, and the refusals.
