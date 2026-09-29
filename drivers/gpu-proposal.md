# Proposal: one GPU interface for Venus and AMD hardware

**Status: proposal, accepted 2026-09-28; phases 1 to 4 done, phase 5 written.** Written for the second half
of step 6 of the [AMD GPU bring-up](amdgpu/README.md#proposed-bring-up), and what step 7
(RADV) needs from it. [gpu.md](gpu.md) describes the interface as it is today; the
decisions made in review are [at the end](#decisions).

## Summary

1. **The existing `Gpu` interface becomes the device-neutral core, nearly unchanged.**
   Its contexts, blob resources, byte-string submissions on numbered timelines and
   progress page already form a transport for an opaque protocol, the way virtio-gpu's
   context types do. `capabilities` gains a `protocol` field naming what the capset
   describes and what `submit` carries: Venus today, and amdgpu native context next.
2. **AmdGpu serves `Gpu` speaking Mesa's amdgpu native-context protocol**
   ([amdgpu_virtio_proto.h](../external/mesa/src/amd/common/virtio/amdgpu_virtio_proto.h)).
   The driver plays the part [virglrenderer's amdgpu renderer](../external/virglrenderer/src/drm/amdgpu/amdgpu_renderer.c)
   plays for a virtual machine. RADV and Mesa's `amdgpu_virtio` layer run unmodified.
   The Mesa port adds one transport backend, a sync provider and a device lookup, as it
   did for Venus.
3. **One GPU address space per context.** Each `GpuContext` owns a GPUVM page table and
   holds a VMID while it has work queued. The driver's kernel rings, in VMID 0, run the
   client's command buffers in the client's VMID, as amdgpu does.
4. **Memory.** Frame buffer (carve-out) buffers reach clients as revocable
   write-combining physical views, a mechanism that already exists. System-memory
   buffers are scatter pagesets the driver allocates. These are already resident at fixed
   physical addresses, but no process's limit counts them. The driver enforces a
   per-context quota until the kernel can charge them to the client.
5. **Faults.** A GPUVM fault or illegal command marks its context lost. A command-processor
   fault stops the MEC or ME until the GPU is reset (see the
   [reference data](amdgpu/README.md#reference-data)). So until mode2 reset exists, one bad
   command buffer needs a reboot. That is acceptable while developing, and has to change
   before the GPU runs untrusted work.

## Why the native-context protocol

RADV reaches the kernel through `ac_linux_drm.h`, about fifty `ac_drm_*` entry points.
When `is_virtio` is set, they go to `amdgpu_virtio`, which serializes the amdgpu kernel
interface into commands. These are `QUERY_INFO`, `GEM_NEW`, `BO_VA_OP`, `CS_SUBMIT`,
`SET_METADATA`, `BO_QUERY_INFO`, `CREATE_CTX`, `RESERVE_VMID`, `SET_PSTATE` and
`CS_QUERY_FENCE_STATUS`. It sends them through `vdrm`, whose
[`vdrm_device_funcs`](../external/mesa/src/virtio/vdrm/vdrm.h) is the whole transport:
execbuf, flush, blob create, map, wait and close. Its virtgpu and vtest backends are 422
and 1344 lines. [vn_renderer_desktop.c](../ports/mesa/vn_renderer_desktop.c), the Venus
equivalent, is 465.

The protocol also already has the properties DesktopOS wants:

- **Virtual addresses are the client's.** `amdgpu_virtio` allocates GPU addresses with
  libdrm's user-space VA manager, and the driver maps what `BO_VA_OP` names, checking it
  against the context's range.
- **Rings are timelines.** Each available hardware ring gets an index from 1, with 0 for
  work done on the CPU. That index is a timeline in `submit`, and each timeline's
  completed sequence is on the progress page already.
- **Responses are in shared memory.** A command's answer is written to a shared buffer
  (`vdrm_shmem`) at an offset the client chose. That buffer is the context's first
  blob.
- **Synchronization is pluggable.** Semaphores and fences go through Mesa's
  `util_sync_provider`, which vtest already implements without a DRM device.

Alternatives considered:

- **A typed Cap'n Proto interface per operation, with a DesktopOS `ac_drm` backend.**
  This means designing and maintaining a protocol that duplicates the native-context one,
  and writing an `ac_drm` backend several times the size of a `vdrm` backend. It would
  also leave Venus and AMD on different interfaces.
- **Emulating DRM ioctls.** This would bring file descriptors, GEM handles and DRM's
  lifetime rules into the system for one client library.

The protocol is not frozen: the capset carries a wire-format version, and Mesa and
virglrenderer are pinned together in this tree. Commands the driver does not implement
answer an error, as virglrenderer does for queries its host lacks.

## The core interface

The proposed change to [gpu.capnp](gpu.capnp) is small:

```capnp
enum GpuProtocol {
  venus @0;           # capset: the Venus capset; submit: Venus command streams.
  amdgpuNative @1;    # capset: virgl_renderer_capset_drm (context type AMDGPU);
                      # submit: amdgpu native-context commands.
}

interface Gpu {
  capabilities @0 () -> (device :Text,
                         protocol :GpuProtocol,
                         capsetVersion :UInt32,
                         capset :Data,
                         apertureSize :UInt64,
                         blobAlignment :UInt32,
                         maxTimelines :UInt32);
  createContext @1 (name :Text, timelines :UInt32)
                   -> (context :UInt32 $Rpc.handle(channel),
                       progress :UInt32 $Rpc.handle(pageset));
}
```

`GpuContext` and `GpuResource` keep their methods. Their comments stop describing
virtio flags as the only meaning: `memory` and `flags` in `createBlob` stay virtio-gpu's
blob fields, which both protocols use. For amdgpu, `blobId` names the buffer an earlier
`GEM_NEW` created. `present` answers `kNoCall` from AmdGpu until the display step.

**Finding a GPU.** AmdGpu already presents the device class `gpu`. Its class interface
becomes `Gpu`, so `gpu/0` opens it. `libgpu` looks for `gpu/*` first and then falls
back to `Display.accelerator` on `display/0`, which VirtioGpu keeps serving. It takes the
first of these speaking the protocol the caller asks for, so the Venus ICD and RADV each
find their own device on a machine that has both.

**libgpu.** `desktop_gpu_open` takes the wanted protocol, and `desktop_gpu_capabilities`
reports it. Nothing else changes.

## AmdGpu as a native-context server

Each `GpuContext` becomes an `AmdGpuContext` in the driver, holding:

- **A VM:** a GPUVM page table in the four-level format [vm.cpp](amdgpu/vm.cpp) already
  writes, its tables drawn from the carve-out heap. The VA range `DEV_INFO` reports is the
  client's to allocate from.
- **A VMID, when it has work.** There are 15 per hub. To start, a context takes one at
  creation and gives it back at destruction, and a context made while none is free is
  refused with `kNotReady`. The bring-up check keeps VMID 1, leaving 14. Assigning them per submission, as amdgpu's VMID manager does, can
  come later: the ring already has to flush the VMID after each `BO_VA_OP`, so this is
  a policy change, not a new mechanism.
- **Buffers.** `GEM_NEW` creates one in a heap: `VRAM` from the carve-out, `GTT` from
  system memory. It is recorded under the request's `blob_id`, and `createBlob` then
  turns it into a `GpuResource`. `BO_VA_OP` writes or clears PTEs for the buffer's pages
  in the context's VM.
- **Response memory.** The first blob, created with blob ID 0, is the `vdrm_shmem`
  buffer the driver writes answers into.

**Submission.** `CS_SUBMIT` carries chunks: indirect buffers, dependencies and a
fence. The driver checks each indirect buffer lies in a range mapped in the
context's VM, as `amdgpu_cs_find_mapping` does. It then appends to the matching kernel
ring:
1. The VM flush for the context's VMID, if its page table changed since this ring last
   flushed the VMID. Each ring tracks that itself, since another ring's flush may not
   have run yet. This is amdgpu's pipeline sync, a wait for the ring's earlier work,
   then `gfx_v9_0_ring_emit_vm_flush`: the table base written through the ring, then an
   invalidate request and wait.
2. An `INDIRECT_BUFFER` naming the VMID.
3. A `RELEASE_MEM` of the ring's own fence to its writeback page in the carve-out,
   whose interrupt has the driver raise the context's completed sequence for that
   ring's timeline on its progress page. Its cache actions write back the GPU's L2
   before it writes its value, which is what makes the client's work in NC system
   memory visible to the processor. The value itself must go to uncached memory: one
   written to NC memory stays in the L2 (see the
   [reference data](amdgpu/README.md#reference-data)).

The rings are the graphics ring and one compute queue that the bring-up already starts.
SDMA is not offered as a transfer queue at first; RADV uses one only when asked.
Dependencies on another timeline or context are waited for in the driver before the
packets are appended. That delays a submission but does not block the ring.

**Queries.** `QUERY_INFO` answers amdgpu's `AMDGPU_INFO_*` queries in Linux's layouts:
`DEV_INFO`, `HW_IP_INFO`/`COUNT`, `FW_VERSION`, `MEMORY`, `VRAM_GTT` and `GPUVM_FAULT`,
plus whatever else `ac_query_gpu_info` needs. As with the register values, the expected
answers should come from Linux on the laptop, for example `RADV_DEBUG=info` together
with a small program calling `amdgpu_query_info`.

**Faults.** The pump already decodes GPUVM faults by VMID. A fault on a context's VMID,
a privileged-register interrupt or a bad opcode on its ring marks the context lost on
its progress page. Graphics and compute shaders can raise retry faults, which the
command processor never does. Those should be answered as `amdgpu_vm_handle_fault`
answers them for a context that is not a compute process's: map the dummy page and let
the access retry, so a stray shader read completes instead of stalling. A
command-processor fault still wedges its micro engine; see Summary item 5.

**Driver structure.** Today [amdgpu.cpp](amdgpu/amdgpu.cpp) runs the bring-up as a
chain of checks. Serving `Gpu` makes it: initialize, keep the confirmed non-destructive
checks (ring tests, one fence per engine), then serve. The VMID 1 fault check ends with
the first MEC wedged, so it moves behind a boot-command-line switch and stops running
by default.

## Memory

| Heap | Backing | Client mapping | Status |
|---|---|---|---|
| VRAM | The carve-out, above the firmware framebuffer and below the driver's 8 MB | `createPhysicalView`, write-combining, revoked when the buffer is destroyed | Mechanism exists (VirtioGpu's aperture uses it) |
| GTT | `pagesetCreateScatter` pages, PTEs marked system and snooped | The same pageset, write-back | Exists; accounting missing |

Scatter pagesets are already what the README's "pinned system memory" asked for. They
are fully resident at physical addresses fixed at creation. They are not on the
compression list, and are neither pager-backed nor volatile, so reclaim never takes
their pages. What is missing is accounting: a pageset's pages are not an address
space's private pages, so no process limit counts them and `Process::largest` never
ranks by them. GPU memory would be invisible to both.

Proposed handling:

- **First:** the driver caps each context's GTT and VRAM, with totals configurable in
  settings. It is the only place that can see them.
- **Later, a kernel change:** let a scatter pageset be charged to a process other than
  its creator, and count charged pages in `setPageLimit` and `largest()`. The same gap
  applies to any service allocating shared memory on a client's behalf, such as the
  compositor's surfaces. So this is general work, not GPU work, and wants its own
  proposal.

Pinning client-allocated pages (`userptr`, `VK_EXT_external_memory_host`) is not
needed. RADV does not require it, and `amdgpu_virtio` does not offer it.

A buffer's pages must outlive the GPU's use of them. Destroying a buffer clears its
PTEs, then waits for every fence the context had issued, then frees or revokes. Closing
a context waits for its rings in the same way. A client that exits mid-frame therefore
holds memory until its last submission completes. If that submission hangs, the memory
is held until reset.

## The Mesa port

Written; [ports/mesa/README.md](../ports/mesa/README.md) describes it.
[mesa-port.py](../tools/mesa-port.py) builds RADV with ACO for x86-64 in the same Meson
configuration as Venus, from its hard-linked tree:

- **A `vdrm` backend,** [vdrm_desktop.c](../ports/mesa/vdrm_desktop.c), implements
  `vdrm_device_funcs` over `libgpu`: execbuf to `desktop_gpu_submit`, blob create and map
  to resources, and waits to the progress page. `vdrm_device_connect` selects it in place
  of virtgpu or vpipe.
- **A sync provider** in the same file implements syncobjs in the process on completion
  tokens, the model the Venus renderer uses for its syncs. It covers binary and timeline
  semaphores and fences within one process. Export and import, and so sharing with the
  compositor, are not offered, as for Venus.
- **RADV's device enumeration** ([radv_desktop.c](../ports/mesa/radv_desktop.c)) looks up
  the first GPU whose protocol is `amdgpuNative`, and passes `is_virtio` with no file
  descriptor.
- **libdrm** comes from its submodule as Mesa's own subproject, linked statically into
  both drivers, which are its only users. On the native-context path nothing calls its
  ioctls.

`vkinfo` and the Graphite test run unchanged against RADV, with loader order deciding
between Venus and RADV where both exist.

A side effect is that VirtioGpu could offer `amdgpuNative` too, when a Linux host's
virglrenderer exposes the DRM AMDGPU context type. RADV would then run in a virtual
machine on an AMD host. This is not a goal, but nothing here prevents it.

## Phases

Each phase is testable on its own, in QEMU or UTM where possible and on the laptop
otherwise.

1. **Core interface.** Done: `protocol` is in [gpu.capnp](gpu.capnp), `libgpu` opens a
   GPU by protocol, and AmdGpu answers `Gpu` with `kNoCall`. The Venus suite passed on
   UTM 5.0.6 for both architectures (`tools/run.py test <arch> --headless --graphics
   vulkan`, 2026-09-28).
2. **Driver memory and VMs.** Done: a carve-out heap, per-context page tables and
   VMIDs, and GTT scatter buffers under a fixed quota. The VMID check runs through a
   context and writes fences into its GTT memory, mapped NC and UC, through the
   context's page tables. Confirmed on the laptop with commit `ebabafc4`.
3. **Kernel rings run client work.** Done: VM flush and `INDIRECT_BUFFER` in a VMID on
   the graphics ring and compute queue, with completions on the context's progress page
   ([submitter.cpp](amdgpu/submitter.cpp)). The check has indirect buffers the driver
   builds in a context's VM write values through both rings, remapping the target
   between rounds so that only the ring's own flush puts each value in the right page.
   Confirmed on the laptop with commit `e923046c`.
4. **Native-context server.** Done: every command amdgpu_virtio sends, with the shared
   response buffer, `QUERY_INFO` against Linux's answers, and the fault check behind
   `amdgpufault=1`; see step 16 of the driver's
   [current behavior](amdgpu/README.md#current-behavior). The TestSuite's
   [amdgpu test](../apps/testsuite/amdgpu.cpp) drives the protocol directly and passed on the
   laptop with a build of `0791ee36`; in QEMU it finds no such GPU. The fault check
   raised and decoded its fault on the laptop too.
5. **Mesa.** Written: libdrm, RADV with ACO, the `vdrm` backend, the sync provider and
   enumeration; see [the Mesa port](#the-mesa-port). The suite loads both drivers on both
   architectures, and Venus still passed on UTM. To be confirmed by vkinfo and the Graphite
   test on the laptop (step 7).

## Decisions

Made in review on 2026-09-28:

1. Mesa's `amdgpu_virtio` layer, and the native-context protocol under it, is the
   contract between RADV and the driver.
2. A quota the driver enforces is enough for now. Charging shared pagesets to the
   client is separate kernel work, for later.
3. libdrm comes in as a submodule rather than as shims.
4. `libgpu` looks for `gpu/*` first and falls back to `Display.accelerator`. VirtioGpu
   does not present `gpu/0`.
5. Mode2 GPU reset comes after RADV runs. Until then, a command-processor fault needs a
   reboot.
