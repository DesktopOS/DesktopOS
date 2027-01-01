# Native GPU service

[`Gpu`](gpu.capnp) is the same interface whatever the device: `capabilities` names the
`GpuProtocol` its capset describes and its contexts' submissions carry. The
[AMD GPU driver](amdgpu/README.md) speaks the `amdgpuNative` protocol, Mesa's amdgpu
native context; see [The AMD native context](#the-amd-native-context) below, and the
driver's [README](amdgpu/README.md#current-behavior) for its behavior step by step. The Intel and
Apple drivers speak [native contexts](#the-intel-native-context) of
[their own](#the-apple-native-context). What of a driver's
service does not depend on the device is a [library](gpuservice/README.md) another driver can
serve through a backend of its own.
VirtioGpu speaks the `venus` protocol when virtio-gpu negotiated VIRGL, blob resources
and context initialization, published a valid host-visible shared-memory aperture, and
supplied a Venus capset. Firmware displays and incomplete virtio devices have no GPU.

## GPU devices

A display driver whose device has a GPU offers it in two places:

- **The `gpu` device.** The display is also `gpu/N`, through the manifest's `presents`
  (see [Authority and binding](README.md#authority-and-binding)), and that name's class
  interface is `Gpu`. This is how programs reach a GPU to draw with: they declare
  `devices:gpu`, which does not let them set modes, blank the screen or change its
  brightness. VirtioGpu presents it only when Venus was negotiated; the AMD driver
  presents it at once, before bring-up has decided whether the GPU works, and its calls
  wait for that, answering `kNoCall` if bring-up failed.
- **The display's accelerator.** [`Display.accelerator`](display.capnp) on `display/N`
  returns a channel to the same GPU, answering `kNoCall` where there is none. On a Mac it is a
  [stand-in for the GPU](#gpu-devices), in the display's driver.
  `Output.frame` and `Output.flush` remain available independently.

The two differ only in presenting. The screens, the display's outputs, are the display's, so
only resources made or adopted through the accelerator can be shown with `GpuResource.present`,
which names the lit output to show the resource on; through the `gpu` device it answers
`kAccessDenied`. A program that draws through the `gpu` device and
presents through the display, as Mesa's `VK_KHR_display` does, exports what it drew and
adopts it through the accelerator: `Gpu.adopt` takes a channel to any of the driver's
resources and returns another that can do what that connection's resources can. The
driver recognizes the channel by its far end, which `objectInfo` names (`ChannelInfo`),
so it cannot be handed a channel to something else. Every driver that has both a GPU and its display
shares and adopts its resources this way.

On an Apple silicon Mac the GPU and the displays have a driver each, so the display is no `gpu` device and
the GPU has no display. The accelerator is then the display driver's own, which adopts the GPU driver's
resources and presents them, and does nothing else: it makes no context, and its resources cannot be mapped
or shared. It asks for the resource's memory with `GpuResource.map` on the channel it is given, which it
waits a second for, and has its displays reach that memory with
[`deviceMap`](../common-include/base/system/device.h). The compositor, which adopts what clients hand it,
first has the GPU's driver adopt a buffer and hands the display a channel that driver just made, so no
client is on the other end or can hold it up.

The suite checks that every `gpu` device but [TestGpu's](../services/vms.md#testing-the-gpu) and a Mac's
has a display's driver and firmware name, and, with `--graphics vulkan`, that there is one and that its
resources are not presented. [presenting.cpp](../apps/testsuite/presenting.cpp) shows a buffer on a Mac's
display, which the [Mac model](../tools/macmodel/README.md) has with `--hardware`.
[vkpresent](../apps/vulkan/vkpresent.cpp) and [graphitepresent](../apps/vulkan/graphitepresent.cpp)
adopt what they drew through the accelerator and present it, on any of them;
[testAmdGpuPresentation](../apps/testsuite/amdgpu.cpp) checks the AMD driver's presenting
directly.

[libgpu](../library/gpu/README.md)'s `desktop_gpu_open` opens the first GPU speaking the
protocol its caller asks for, trying each `gpu/*` device in the order the registry lists
them, so Venus and RADV each find their own device on a machine that has both.
`desktop_gpu_open_display` opens the accelerator of `display/0` instead, whatever it
speaks, for code presenting on that display.

## Sharing memory between contexts

`Gpu.adopt` and `GpuResource.share` give more channels to one resource, but its command ID
still names it only in the context that made it. `GpuContext.attach` makes it a resource of
another context too: the new channel's `commandId` names it in that context's command
streams, which can map and use its memory. This is how one process's GPU work reads what
another's drew, as a dma-buf imported into another process's address space does on Linux;
the compositor samples [buffers clients draw on the GPU](../services/windows.md#buffers-drawn-on-a-gpu)
this way. Mesa's import path reaches it through `vdrm`'s `dmabuf_to_handle` in the
[port](../ports/mesa/README.md#radv).

The memory lasts until every context holding it has let it go, so a client that exits does
not free memory the compositor's submissions still read. A channel from `share` or `adopt`
holds it too, as a dma-buf's descriptor does: destroying the resource, or closing the context
that made it, takes it from that context, and whoever has such a channel can still attach the
memory, share it again and read its size. It can no longer be mapped or presented, and has no
command ID until it is attached. The memory is freed when the last of those channels closes and
no context has it. A program can therefore import a buffer whenever it first needs to: Chromium
imports a video frame when it is first drawn, which can be after the frame's decoder has closed.
The context's own channel, the one `createBlob` or `attach` answered with, does not keep the
memory once the resource is destroyed.

System memory stays charged to the program that made it until it is freed. The AMD driver counts
memory against the limits of the context that made it until that context releases it, and the
Intel driver until it is freed. An attached
resource cannot be mapped by the CPU. The AMD, Intel and Apple drivers attach their buffers; VirtioGpu
answers `kNoCall`: another connection can present its resources, but only the context that
made one names it in commands, and destroying one ends it for every channel. The suite's
[GPU memory sharing test](../apps/testsuite/gpusharing.cpp) checks these lifetimes in the service
those three share.

A context's caller may choose a resource's command ID when it creates or attaches it, as long as
no other resource of the context has that ID, since a virtual machine's kernel numbers its
resources and its programs name them by those numbers ([virtual machines](#virtual-machines)).
VirtioGpu, which numbers its resources for the host, answers `kNoCall` to one that does.

## Virtual machines

The programs in a [virtual machine](../services/vms.md) reach the GPU through the process that
runs it, VmWorker, which makes a context for each of theirs and passes their commands on as
they are. To the driver it is one client, whose connection carries the scope `devices:gpu-guest`.
Only VmManager holds that scope, to give it to its workers. The service treats the client
differently in two ways ([gpuservice/server.h](gpuservice/server.h)):

- It may hold 64 contexts where another program's session may hold 16.
- Each context is named for the program in the virtual machine that made it, as Linux's
  virtio-gpu driver names it, and that program is blamed for its own hangs. Programs name
  themselves, so the virtual machine as a whole is also counted, and after more than five hangs in
  a minute it is not served again until it is started again. That is below the eight after which
  the driver serves no client.

Its memory is charged to the worker, which the virtual machine's own memory is charged to.

## Client isolation

What a client holding a `gpu` device can reach was reviewed by reading both drivers on 2026-10-26,
for [security.md](../security.md#gpu); nothing below was tested by an attack.

- **Memory.** In the AMD driver's own logic no client reaches memory it was not given. Clients
  submit only to the graphics and compute engines and, where it passed its check, the video
  engine; each submission runs in a VMID that holds its context's page tables, which the driver
  writes into the ring and the client cannot choose; mappings must lie inside the client's
  own buffers, and it controls only their access and memory-type bits; new memory is zeroed; sharing
  goes only through channels a client holds. This rests on the command processor's firmware keeping
  privileged registers from user command buffers, as Linux's amdgpu also assumes, and for the video
  engine, added after the review, on its firmware reaching a client's messages and frames through
  the VMID the submission names, and on the engine's own limit on which registers an indirect
  buffer may write, which the driver sets as amdgpu does; neither driver parses its buffers.
  VirtioGpu names no
  virtio identifier to its clients, but Venus streams reach the host unparsed, so isolation between
  contexts is the host's virglrenderer's.
- **Availability.** A shader that does not end has its own context's waves killed and that
  context lost. Any other hang, and a fault, has the AMD driver reset the GPU, which loses every
  context with work in flight, not only the one at fault, and blanks the screen while it runs.
  Each reset is blamed on the program whose work the hung ring was stuck on, which the Device
  Manager names with each connection (`DeviceProvider.connect`): a program blamed for more than
  three in a minute is not served the GPU again until the driver starts again, its contexts lost
  and new ones refused, and after more than eight in a minute, whoever they were blamed on, no
  client is (see [Resetting the GPU](amdgpu/README.md#resetting-the-gpu)). A program's session in
  the Loader may hold 16 contexts. They share the device's VMIDs, less two kept for programs that
  may open the display: the compositor holds one, and two while a context a reset
  lost still has buffers on the screen. Frame buffer memory is shared, with a share kept for the
  display's clients, and system memory is charged to the program that opened the connection each
  context was made through, within a limit per context
  ([Each context's memory](#each-contexts-memory)). VirtioGpu has no such limits.
- **Hardening.** The per-VMID GDS, GWS and OA ranges and shader memory bases are programmed for VMID
  0 only, which amdgpu sets for every VMID; and an attached resource is writable by whoever holds
  it.

So a bundle has `devices:gpu` as it declares it, with no review sheet
([what a bundle may use](../library/loader.md#what-a-bundle-may-use)): a hostile one can cost
other programs their work in flight a few times before it loses the GPU. Still to do are counting
what a context attached and its page tables against its client, and zeroing the other VMIDs' GDS,
GWS and OA ranges.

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

Each context owns a GPUVM page table for as long as it lives. A VMID, one of 1 to 15, is assigned to
it when it submits work and stays its own until another context needs one and none is free: then
the context unused longest that has no work in flight gives its VMID up, as amdgpu's
`amdgpu_vmid_grab` takes them back. If every context holding one has work in flight, the
submission waits. The contexts of programs that may open the display keep theirs from creation, so
the compositor never waits for one. The VMID and table are the same on both of the GPU's memory hubs, the GFXHUB for the graphics and compute
engines and the MMHUB for the video engine, rather than a VMID per hub as amdgpu grabs them
([drivers/video.md](video.md#one-vmid-on-both-hubs)). `GEM_NEW` makes a buffer in one of two
heaps:

| Heap | Backing | Client mapping |
| --- | --- | --- |
| VRAM | The carve-out, above the firmware framebuffer | A view of the carve-out, write-combining, revoked when the buffer is destroyed |
| GTT | Device memory in scattered pages, PTEs marked system and snooped | The same pageset, write-back |

Unmapping or destroying a buffer frees its addresses for another mapping at once, but its PTEs
stay until every fence its context had issued has passed, as amdgpu syncs a VM's unmapping to the
VM's own submissions: Mesa frees buffers its submissions in flight still read. A destroyed
buffer is then freed or revoked, so a client that exits mid-frame holds memory until its last
submission completes. A
GPUVM fault or illegal command on a context's VMID marks it lost on its progress page, and a hung
ring has the driver reset the GPU, which loses every context with work on the rings
([Resetting the GPU](amdgpu/README.md#resetting-the-gpu)).

### Each context's memory

The two heaps are limited differently, since one is a fixed pool and the other the machine's
memory:

- **VRAM is shared.** The carve-out is reserved at boot whatever runs, so a context takes what it
  asks for while any is left beyond a share kept for the display's clients: 512 MB, or a quarter
  of the heap if that is less (`kDisplayReserve` in [amdgpu.cpp](amdgpu/amdgpu.cpp)). Only those
  clients may take it, since `GpuResource.present` shows frame buffer memory alone and the
  compositor must always find room for its surfaces. Buffers never move, so the first to ask
  keeps it until it frees it. Mesa asks for VRAM with GTT as the fallback (RADV by default,
  radeonsi on an APU), so a context that finds the heap taken goes on in system memory, which on
  an APU is the same memory. The carve-out is no process's memory, so it counts against no page limit.
- **GTT is charged to the client.** Every page of system memory a context allocates is charged
  with `pagesetCharge` to its payer: the program that opened the connection it was made through,
  the `gpu` device or the display whose accelerator it is, which the Device Manager passes on
  with the connection
  ([charging a service's clients](../kernel/memory/memory.md#charging-a-services-clients)). Its
  page limit and the out-of-memory killer then count it against the client rather than the
  driver, and a context whose payer has ended can allocate no more.
  The pages stay charged to that payer while any context holds the buffer, and move to the
  driver if the payer exits first, as the driver maps them too
  ([pageset charges](../kernel/memory/memory.md#pageset-charges)). Each context may hold half
  the machine's memory, which is what amdgpu's GTT comes to by default (TTM's limit on the pages
  GPU drivers allocate). Linux holds every client together to that; here each context may have
  it, and the charge is what keeps several from taking the machine.

Page tables come from the heap and are not counted against either. A context is told of its
heaps as it may use them (the driver's [reference data](amdgpu/README.md#reference-data) has the
answers): VRAM's size is what it may take of the heap and its usage how much of that anyone
holds, since contexts share it, and GTT's are its own limit and usage. Mesa sizes its Vulkan
heaps and budgets from those answers, so the budget it reports to an application is what the
driver would give at the time, though another context may take shared memory after. A refused
`GEM_NEW` is logged with the context's program and those figures, since the client learns of it
only as `ENOMEM`.

## The Intel native context

The [Intel GPU driver](intelgpu/README.md#the-xe-native-context) serves the `xeNative` protocol,
[`<gpu/xe_native.h>`](../user-include/gpu/xe_native.h), which ANV speaks through the
[Mesa port](../ports/mesa/README.md#anv), and Intel's media driver through the same layer
([ports/media-driver](../ports/media-driver/README.md)).
Mesa's Intel native context speaks only i915's interface, which never supported Xe3, so ANV
needs a protocol shaped like xe's (`drm-uapi/xe_drm.h`). A community one exists
([xe-native-context-enablement](https://github.com/cmspam/xe-native-context-enablement)); it was
read on 2026-12-01 and kept as a draft only, since fixing it (query input, bind ordering, results
for buffer creation and execution, a version check) changes its wire format anyway. The protocol
here keeps its shape: the client chooses GPU addresses, commands mirror `DRM_IOCTL_XE_*`, each
exec queue is a timeline, and buffers are blobs.

- **Capset.** `virgl_renderer_capset_drm` with a DesktopOS context type of its own and the PCI
  identity, plus the protocol's version, which the client checks, how many exec queues a context
  may hold, and the PAT index compressed memory is bound with, or none where nothing may be
  compressed ([Compression](intelgpu/README.md#compression)).
- **Commands**, each with a response the client checks against what it asked for:
  - `DEVICE_QUERY` with the query's input (`ENGINE_CYCLES`'s engine and clock, `UC_FW_VERSION`'s
    type) and an offset, so an answer larger than the response memory comes in parts. The
    driver answers CONFIG, ENGINES, MEM_REGIONS, GT_LIST, GT_TOPOLOGY, HWCONFIG, UC_FW_VERSION
    (the GuC's submission interface, and the HuC's release where it runs) and ENGINE_CYCLES (its
    CPU timestamp in the clock asked for) as xe answered them on the laptop, and refuses OA_UNITS,
    EU_STALL and PXP_STATUS.
  - `GEM_CREATE` (system memory only, as on any integrated GPU), answered with the size, then
    claimed as a blob; buffers private to a VM cannot be shared.
  - `VM_CREATE` (scratch pages or not; fault and long-running modes refused) and `VM_DESTROY`.
  - `EXEC_QUEUE_CREATE` (placements on one engine class, priority, and the bind class for sparse
    binding), answered with the queue and its timeline; `EXEC_QUEUE_DESTROY`; and the ban
    property, also kept in the shared page.
  - `VM_BIND` of maps, NULL maps and unmaps, with xe's PAT rules ([Page tables](intelgpu/README.md#page-tables)),
    on timeline 0 or a bind queue's timeline. A buffer's first compressed map waits for its flat
    CCS to be cleared. Either way the bind is done when answered, since the driver waits for the
    VM's jobs before unmapping. User pointers are refused.
  - `EXEC` of one batch, or none, on its queue's timeline. It has no answer: a batch that cannot
    be submitted fails the submission, and a job the GPU could not finish bans its queue.
- **Synchronization** needs nothing of the protocol: syncobjs stay in the client, as for the AMD
  context, and ride submissions as their dependencies and completions. ANV uses no user fences.

The `Gpu` service around a protocol, the connections, contexts, resources, sharing, attaching,
timelines and progress pages, the vdrm framing and response memory, and the charging of memory to
clients, is the same for both drivers. It is the [native GPU service library](gpuservice/README.md),
which each driver serves through a backend of its own. The Intel driver presents linear and Tile4
buffers that fill the panel, Tile4 compressed too where it offers compression ([Presenting from the
GPU](intelgpu/README.md#presenting-from-the-gpu)).

## The Apple native context

The [Apple GPU driver](applegpu/README.md) serves the `asahiNative` protocol, Mesa's own native context for
this GPU ([asahi_proto.h](../external/mesa/src/asahi/lib/asahi_proto.h), over the structures of
[asahi_drm.h](../external/mesa/include/drm-uapi/asahi_drm.h)), which Honeykrisp speaks through the
[Mesa port](../ports/mesa/README.md#honeykrisp). The driver plays the part virglrenderer and Linux's
driver play together for a virtual machine.

The GPU is a `gpu` device of its own with no display, and its resources are presented by adopting them
through the [display driver's accelerator](#gpu-devices).

- **Capset.** `virgl_renderer_capset_drm`, with context type 4 and wire format 2.
- **Commands.**
  - `GET_PARAMS` describes the GPU: its generation, cores, address range and limits.
  - `IOCTL_SIMPLE` carries `GET_TIME`, `VM_CREATE`, `VM_DESTROY`, `QUEUE_CREATE` and `QUEUE_DESTROY`, whose
    answers are in the response memory.
  - `GEM_NEW` makes a buffer, for a blob to claim, and may map it at once. It has no answer. Every
    buffer is system memory, mapped write-back for the client, whose caches the GPU goes through.
  - `VM_BIND` maps and unmaps, in order, each done before the next command. It has no answer.
  - `GEM_BIND_OBJECT` gives the firmware a buffer to write times in.
  - `SUBMIT` takes up to 64 dispatches and scenes, on its queue's timeline.
- **Timelines.** Zero, and one for each of four priorities, which queues of that priority share and
  complete on in the order they were submitted. A client whose connection is not the display's may not
  use the two highest.
- **Errors.** A command that fails with no answer of its own raises `async_error` in the shared memory. Work
  that cannot finish loses its context ([Faults](applegpu/README.md#faults)), and no other.
- **Memory.** A context may hold half the machine's memory, charged to its payer as
  [GTT is](#each-contexts-memory), page tables aside. A buffer's mappings end with the last resource for
  it, since Mesa does not take them away.

A client's work runs in the address space its queue names, which holds its own buffers, with what the driver
and firmware share out of its reach ([Address spaces](applegpu/README.md#address-spaces)).

## VirtioGpu's service

The service exposes context and resource capabilities. Virtio context and resource
identifiers stay inside `VirtioGpu`; clients transfer channels, metadata and completion
tokens. `submit` answers once the command is queued to the device, so anything the client
queues afterwards reaches the device after it. Completion is reported through the context's
progress page, a read-only page laid out as [`desktop_gpu_progress`](../user-include/gpu/progress.h):
when the host answers the fenced command, meaning host processing and GPU work on its timeline
have finished, the driver raises that timeline's completed sequence, increments a generation
word and wakes futex waiters on it. A failed submission marks the context lost instead. Submission
dependencies must be completed tokens from the same context.

`present` sends `SET_SCANOUT_BLOB` and then `RESOURCE_FLUSH`, unfenced, and returns with
timeline zero once both are answered, since the blob is on the screen by then; the AMD driver's
instead completes at a flip, on a timeline of its own. No fence is needed, since the caller
finishes the pixels first, and UTM's QEMU retires a fence that carries no ring index only when
the low 32 bits it signals reach the command's whole 64-bit fence ID, which a token holding its
context in the high half never does. The framebuffer goes back on the screen at the next
`Output.flush`, resize or unblanking, and before the shown blob is destroyed, so the scanout
never names a freed resource. A resource is served on every channel `createBlob`, `share` and
`adopt` gave for it, presents through those made or adopted through the accelerator, and is
released when the last closes, at `destroy`, or when the context that made it closes. The
driver destroys a released resource once no channel serves it and none of its calls is still
being answered, and a closed context or connection, with its resources, once none of their calls
is, which closes any of their channels a client still holds.

Mappable host blobs receive ranges from the host-visible aperture when `map` is called.
The returned pageset covers only that range and enforces the cache mode returned by
`RESOURCE_MAP_BLOB`. Before `UNMAP_BLOB`, resource destruction or client teardown can make
the range reusable, the driver permanently revokes every mapping of the pageset. A failed
unmap leaves the range quarantined.
On cacheable mappings, clients write back dirty lines before host access and
invalidate lines after host writes are complete. They must coordinate ownership
of each affected cache line; the cache operations do not synchronize GPU work. On x86-64
the cache system calls do nothing, which suits memory the host's GPU snoops; Venus flushes the
lines of memory it does not itself ([Venus](../ports/mesa/README.md#venus)).

Commands to the device run concurrently, each in its own slot of the driver's DMA pool: one
large slot for attach-backing and capsets, and up to fifteen one-page slots for everything else.
The host answers a fenced `submit` only when its GPU work completes, which holds that slot but
nothing else, so `Output.flush` proceeds while GPU work runs. Fenced commands may hold all but
four small slots, so unfenced commands always find one however much GPU work is queued. Commands
wait for a free slot rather than failing; a client queuing faster than the GPU finishes has its
`submit` answered late. Flushes, resizes and `present` take turns on the displayed resource; a
resource's own `map`, `unmap`, `present` and destruction take turns with each other; and a
context's destruction waits for its commands in flight. Both rely on the host answering every
fenced command, also for a context it has ended; on UTM that takes a fix in the runtime's
launcher ([a crashed render worker](../tools/utm/README.md#a-crashed-render-worker)). Completion
tokens can complete out of order, so a dependency is checked against the context's unanswered
tokens rather than its latest.

On 2026-09-26, with the UTM 5.0.6 aarch64 test build, a temporary test kept the GPU busy with
submissions of about 100 ms each while making 60 small `Output.flush` calls. All 60 completed,
with a mean of 0.85 ms and a maximum of 3.1 ms.

On the UTM machine the screen comes from 2D resources until a Venus program presents; see
[Scanout of Venus memory](../tools/utm/README.md#scanout-of-venus-memory) for what the host
must offer.

The compositor runs an allocation, mapping and revocation probe when this service is present,
then composes on the CPU: VirtioGpu does not attach resources to other contexts, so the
compositor's [GPU backend](../services/windows.md#backends) runs only on the AMD, Intel and Apple drivers.
The optional
[Mesa Venus ICD](../ports/mesa/README.md#venus) uses this service, and Skia Graphite draws
offscreen through it; [RADV](../ports/mesa/README.md#radv) uses the AMD driver's in the same
way. See the [drawing library](../library/drawing/README.md#vulkan).
`--graphics=auto` therefore selects the CPU QEMU path. `--graphics=vulkan` boots a machine with a
Venus GPU, where the test suite requires [vkinfo](../apps/vulkan/vkinfo.cpp) to complete a
submission and Graphite to draw. On a Mac that is the [UTM machine](../tools/utm/README.md). On
Linux it is QEMU's own `virtio-gpu-gl-pci` ([linux_runtime.py](../tools/linux_runtime.py)), which
passes the guest's Vulkan to the host's drivers. It needs QEMU's OpenGL modules, a Vulkan driver for
the host's GPU and the right to open its render node, which on Ubuntu is membership of the `render`
group; `tools/run.py` says which is missing. Under KVM on an Intel processor it also has KVM map
the GPU's memory with the caching the guest asks for (`honor-guest-pat`), without which the two see
different contents.

The host's software driver, where it is installed, is a second device there. `vkpresent` and
`graphitepresent` take the first device that can share images with the display, which is the
software one where the host's GPU cannot, as Radeons before GFX9 cannot with Mesa 26.2.
On 2026-12-17 the whole x86_64 suite passed this way under KVM, with QEMU 11.0.3 and Mesa 26.2.4 on
a Radeon Pro WX 7100.
