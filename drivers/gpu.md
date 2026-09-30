# Native GPU service

[`Gpu`](gpu.capnp) is the same interface whatever the device: `capabilities` names the
`GpuProtocol` its capset describes and its contexts' submissions carry. Two places can
offer it: the class interface of a `gpu` device, which no driver presents at present, and
[`Display.accelerator`](display.capnp), which returns a channel speaking `Gpu`. The
[AMD GPU driver](amdgpu/README.md) is a display whose accelerator speaks the
`amdgpuNative` protocol, Mesa's amdgpu native context; see
[The AMD native context](#the-amd-native-context) below, and the driver's
[README](amdgpu/README.md#current-behavior) for its behavior step by step.
VirtioGpu's speaks the `venus` protocol when virtio-gpu negotiated VIRGL, blob resources
and context initialization, published a valid host-visible shared-memory aperture, and
supplied a Venus capset. Firmware displays and incomplete virtio devices answer `kNoCall`
there. `Display.frame` and `Display.flush` remain available independently.

[libgpu](../library/gpu/README.md) opens the first GPU speaking the protocol its caller
asks for, trying each `gpu/*` device in the order the registry lists them and then the
accelerator of `display/0`. Venus and RADV thus each find their own device on a machine that
has both. VirtioGpu does not present `gpu/0`.

## The AMD native context

The AMD driver speaks the protocol Mesa's `amdgpu_virtio` layer sends
([amdgpu_virtio_proto.h](../external/mesa/src/amd/common/virtio/amdgpu_virtio_proto.h)),
playing the part [virglrenderer's amdgpu renderer](../external/virglrenderer/src/drm/amdgpu/amdgpu_renderer.c)
plays for a virtual machine, so RADV runs unmodified above it. RADV reaches the kernel through
about fifty `ac_drm_*` entry points, which with `is_virtio` set become ten commands (`QUERY_INFO`,
`GEM_NEW`, `BO_VA_OP`, `CS_SUBMIT`, `SET_METADATA`, `BO_QUERY_INFO`, `CREATE_CTX`, `RESERVE_VMID`,
`SET_PSTATE`, `CS_QUERY_FENCE_STATUS`) over `vdrm`, whose transport the
[Mesa port](../ports/mesa/README.md#radv) replaces with libgpu. The protocol already fits: the
client allocates its own GPU addresses and the driver maps what `BO_VA_OP` names within the
context's range, rings are numbered timelines with 0 for work done on the CPU, answers go to
shared memory at offsets the client chose (the context's first blob), and synchronization is
Mesa's pluggable `util_sync_provider`. A typed Cap'n Proto interface per operation would have
duplicated the protocol and needed an `ac_drm` backend several times the size, and emulating DRM
ioctls would have brought file descriptors and GEM handles into the system for one library. The
protocol is not frozen: the capset carries a wire-format version, and Mesa and virglrenderer are
pinned together in this tree.

Each context owns a GPUVM page table and one of VMIDs 1 to 15 from creation to destruction, which
a later context may reuse; with none free, a new context is refused with `kNotReady`. `GEM_NEW` makes a buffer in one of two
heaps:

| Heap | Backing | Client mapping |
| --- | --- | --- |
| VRAM | The carve-out, above the firmware framebuffer | A physical view, write-combining, revoked when the buffer is destroyed |
| GTT | Scatter pagesets, PTEs marked system and snooped | The same pageset, write-back |

Destroying a buffer clears its PTEs, waits for every fence its context issued, then frees or
revokes it, so a client that exits mid-frame holds memory until its last submission completes. A
GPUVM fault or illegal command on a context's VMID marks it lost on its progress page. The driver
caps each context's memory itself, since nothing else charges GPU memory to its client; see the
driver's [limitations](amdgpu/README.md#limitations), which also cover the lack of GPU reset.

The rest of this page describes VirtioGpu's service.

The service exposes context and resource capabilities. Virtio context and resource
identifiers stay inside `VirtioGpu`; clients transfer channels, metadata and completion
tokens. `submit` answers once the command is queued to the device, so anything the client
queues afterwards reaches the device after it. Completion is reported through the context's
progress page, a read-only page laid out as [`desktop_gpu_progress`](../user-include/gpu/progress.h):
when the host answers the fenced command, meaning host processing and GPU work on its timeline
have finished, the driver raises that timeline's completed sequence, increments a generation
word and wakes futex waiters on it. A failed submission marks the context lost instead. `present`
returns after the fenced `SET_SCANOUT_BLOB` response, with timeline zero, since the blob is on the
screen by then; the AMD driver's instead completes at a flip, on a timeline of its own. Submission
dependencies must be completed tokens from the same context.

Mappable host blobs receive ranges from the host-visible aperture when `map` is called.
The returned pageset covers only that range and enforces the cache mode returned by
`RESOURCE_MAP_BLOB`. Before `UNMAP_BLOB`, resource destruction or client teardown can make
the range reusable, the driver permanently revokes every mapping of the pageset. A failed
unmap leaves the range quarantined.
On cacheable mappings, clients write back dirty lines before host access and
invalidate lines after host writes are complete. They must coordinate ownership
of each affected cache line; the cache operations do not synchronize GPU work.

Commands to the device run concurrently, each in its own slot of the driver's DMA pool: one
large slot for attach-backing and capsets, and up to fifteen one-page slots for everything else.
The host answers a fenced `submit` only when its GPU work completes, which holds that slot but
nothing else, so `Display.flush` proceeds while GPU work runs. Fenced commands may hold all but
four small slots, so unfenced commands always find one however much GPU work is queued. Commands
wait for a free slot rather than failing; a client queuing faster than the GPU finishes has its
`submit` answered late. Flushes, resizes and `present` take turns on the displayed resource; a
resource's own `map`, `unmap`, `present` and destruction take turns with each other; and a
context's destruction waits for its commands in flight. Completion tokens can complete out of
order, so a dependency is checked against the context's unanswered tokens rather than its latest.

On 2026-09-26, with the UTM 5.0.6 aarch64 test build, a temporary test kept the GPU busy with
submissions of about 100 ms each while making 60 small `Display.flush` calls. All 60 completed,
with a mean of 0.85 ms and a maximum of 3.1 ms.

QEMU on macOS hosts cannot scan out Venus blobs, so the UTM machine is used for offscreen
Vulkan only and its display comes from 2D resources. `present` is for hosts that can scan out
blobs and has not run on one.

The compositor runs an allocation, mapping and revocation probe when this service is present,
then composes on the CPU: VirtioGpu cannot share resources, so the compositor's
[GPU backend](../services/windows.md#backends) runs only on the AMD driver. The optional
[Mesa Venus ICD](../ports/mesa/README.md#venus) uses this service, and Skia Graphite draws
offscreen through it; [RADV](../ports/mesa/README.md#radv) uses the AMD driver's in the same
way. See the [drawing library](../library/drawing/README.md#vulkan).
`--graphics=auto` therefore selects the CPU QEMU path. `--graphics=vulkan` boots the
UTM machine, where the test suite requires [vkinfo](../apps/vulkan/vkinfo.cpp) to complete a
submission and Graphite to draw.
