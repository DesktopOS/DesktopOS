# AMD GPU driver

AmdGpu drives the integrated GPU of Raven-family APUs: Raven (`pci:1002:15dd`),
Picasso (`pci:1002:15d8`) and Raven2, which shares Raven's device ID and is told apart
by its strap revision. These are GFX9 (Vega) parts with a DCN 1.0 display engine, a
PSP 10 security processor and an SMU 10 power controller. It is built for x86-64 only.

## Current behavior

The driver identifies the chip, reports the state firmware left it in, maps the
carve-out and serves [`Display`](../display.capnp) for the surface firmware left on
the screen. It then reads the video BIOS and learns from it and the panel what
lighting the panel again after a suspend takes ([Suspend and resume](#suspend-and-resume)),
asks the SMU what it is running, reads the firmware the PSP will
load, starts the PSP and has it load the engines' firmware, starts SDMA and checks that it writes
memory, takes SDMA's interrupts through the IH and powers SDMA down, starts the CP's graphics
ring and one compute queue, and takes their end-of-pipe interrupts, then runs a second compute
queue in a translated address space and the kernel rings' work in it, and starts and checks the
video engine and powers it down again. It then serves clients
Mesa's amdgpu native-context protocol through [`Gpu`](../gpu.capnp), reached as the
`gpu` device the display presents or as the display's accelerator (see
[GPU devices](../gpu.md#gpu-devices)). Steps 1 to 3 and 6 run before the driver answers the Device
Manager; the rest follow, so the screen does not wait for them. On binding it:

1. Checks the vendor and device ID in configuration space against its chip table.
2. Maps the register BAR (BAR 5). The firmware framebuffer lies in BAR 0 of the same
   function, so PciBus sizes BAR 5 with decoding left on; see
   [BAR sizing](../README.md#enumeration-and-matching).
3. Logs the variant, the frame buffer's range in the GPU's address space and in
   physical memory, and a fixed set of registers: memory size, straps, frame buffer
   location, the graphics block's status and engine control registers, and the PSP
   and SMU message registers.
4. Reads the video BIOS from ACPI's `VFCT` table, attaches the built-in panel and finds the
   other connectors; see [Suspend and resume](#suspend-and-resume) and
   [The other connectors](#the-other-connectors). Then calls `logSync` and sends the SMU the
   four queries amdgpu starts with,
   `GetSmuVersion`, `GetDriverIfVersion`, `GetMinGfxclkFrequency` and
   `GetMaxGfxclkFrequency`, and logs the answers. None changes the SMU's state. The
   mailbox handshake, in [smu.cpp](smu.cpp), is amdgpu's `smu10_smumgr.c`: wait for
   the previous response, clear it, write any argument, write the message, and wait
   for the new response, each wait bounded at 100 ms.
5. Reads the firmware the PSP will load from `/Desktop/Firmware/amdgpu`: ASD, SDMA,
   CE, PFP, ME, both MECs and the RLC, whose file depends on the package; see
   [firmware/README.md](../../firmware/README.md). Each file must pass amdgpu's one
   check, that its header's size is the file's, and hold its image within it. The
   versions are logged. Only Picasso's files are installed, so a Raven or Raven2 logs
   that its files are missing. The video engine's file (VCN) is read last; without it
   the driver goes on without the video engine.
6. Maps the whole carve-out write-combining, as amdgpu maps the GPU's memory for the
   CPU, through a physical pageset at the location the memory controller reports; the
   manifest grants `physical-memory` for it, the only System right the driver holds,
   since the Device Manager cannot know where the carve-out is. VRAM lent to a client
   is a view of this pageset (`pagesetCreateView`). The kernel refuses a physical pageset
   over memory its allocator manages, so a machine whose firmware reported the
   carve-out as RAM would fail here rather than share it. The driver
   checks CPU access by writing 64 bytes 1 GB in, reading them back, and restoring
   what was there, far from the firmware framebuffer at the start and the PSP's
   region at the end.

   It then reads the first display pipe's surface (HUBP 0): its viewport, pitch,
   format, tiling and address. If it is linear 32-bit ARGB inside the carve-out, the
   driver serves [`Display`](../display.capnp) for it in firmware's mode, as
   [display.cpp](display.cpp) describes, and answers the Device Manager; otherwise it
   declines the device, and FirmwareFb shows the screen. `Display` needs nothing the
   later steps do. The `gpu` device it presents and its `accelerator` wait for them, and
   answer `kNoCall` if they fail.
   See [The display engine](#the-display-engine). If firmware left the backlight PWM
   running, the driver takes it over and `Display` sets its brightness; see
   [The backlight](#the-backlight).
7. Logs both memory hubs' apertures and translation controls as firmware left them,
   then starts the PSP as amdgpu does, calling `logSync` before each step: gives it a
   4 KB kernel-mode ring and waits for its answer, then sends `SETUP_TMR` to reserve
   the top 4 MB of the carve-out as its trusted region and waits up to 2 s for the
   fence. The ring, fence and 1 KB command buffer are in the 4 MB below. Unlike
   amdgpu, the driver programs neither hub first; every address it gives the PSP is in
   the frame buffer, which firmware placed. See [psp.cpp](psp.cpp).
8. Has the PSP load the SDMA, graphics (CE, PFP, ME), compute (MEC1 and MEC2) and
   RLC firmware, one `LOAD_IP_FW` command per image in amdgpu's order, each copied
   page-aligned into a staging area in the same 4 MB and preceded by `logSync`. As
   amdgpu does, each compute file becomes two images, the engine's and its jump
   table's, and the RLC file four, its three save/restore lists before the RLC's own.
   The video engine's image follows the RLC's: thirteen images in all, about 1 MB. The
   PSP's answer to that one says where in its trusted region it put the image, which the
   video engine's firmware window then covers; a refusal leaves only the video engine out.
   Display firmware, ASD and the trusted applications are not loaded. Loading starts
   nothing; every engine stays halted.
9. Sets up the MMHUB's VMID 0, the address space SDMA's kernel queue uses, as
   `mmhub_v1_0.c` does: the system aperture over the frame buffer, so a carve-out
   address reaches memory untranslated; the L1 TLB and L2 cache on; and context 0 over a
   2 MB GART range at GPU address zero whose one-page table maps nothing, so a stray
   access faults to a default page in the carve-out. It then flushes VMID 0's
   translations. See [hub.cpp](hub.cpp), which serves both hubs.
10. Sends the SMU `PowerUpSdma`, writes amdgpu's golden SDMA settings, unhalts the
    engine and starts its graphics queue on a 4 KB ring with read pointer writeback,
    as `sdma_v4_0_start` does. There is no doorbell: the driver moves the
    write pointer register, pads each submission to 256 dwords with NOPs as amdgpu
    does, and polls memory. The engine then writes one value (amdgpu's ring test), and
    fills a 64 KB buffer with a pattern followed by a fence; the driver checks every
    dword and a guard on each side. A failure logs the read and write pointers, the
    engine's status and the MMHUB's last fault. See [sdma.cpp](sdma.cpp).
11. Asks the Device Manager for a message interrupt and programs the function's first
    MSI-X vector with it; the table is in the register BAR. It then starts the IH's
    ring 0 as `vega10_ih.c` does, less the doorbell: a 64 KB ring and its write
    pointer writeback in the carve-out, with read pointer re-arm, so each interrupt
    needs the read pointer written back before the next. Unlike amdgpu's ring, which
    is in system memory at a bus address, this one is addressed in the GPU's space
    (`MC_SPACE` 4) through the MMHUB's system aperture. See [ih.cpp](ih.cpp).
12. Runs a pump that, after each interrupt, acknowledges it, takes every IH entry and
    writes the read pointer, in that order (see [Acknowledging](../README.md#acknowledging)),
    and a check that has SDMA write three fences each
    followed by a `TRAP` packet, waiting up to a second for each trap's entry before the
    next. It logs how long each took from submission to the pump taking the entry, which
    the pump timestamps, and on a timeout whether the fence was written and the IH's
    pointers and status. Entries other than those the checks wait for are logged, the
    first sixteen only. Once the traps have arrived, nothing uses SDMA again: the driver
    writes page tables and clears memory with the CPU. So once the engine reports itself idle
    it is stopped as `sdma_v4_0_hw_fini` stops it (context switching, the ring and its
    indirect buffers off, the engine halted), and the SMU is sent `PowerDownSdma` (`0x0d`),
    as amdgpu does before a suspend. amdgpu instead keeps SDMA running for its own copies
    and page table updates, with the hardware power gating `sdma_v4_1_init_power_gating`
    turns on powering it down while it is idle.
13. Once SDMA's traps have arrived, clears the flip status firmware's flips left on the
    first pipe, enables its flip interrupt and flips it to the surface it already shows, as amdgpu does when it first programs the
    plane, calling `logSync` first. Nothing on the screen changes; the flip waits for
    vertical sync. The driver logs whether the flip was pending after the write, when
    it completed (polled every millisecond) and when its interrupt (client DCE, source
    `HUBP0_FLIP_INTERRUPT`) reached the pump, which acknowledges it at the pipe. The
    result does not stop bring-up. On the laptop with commit `cff0b3b7`, the flip was
    pending after the write and completed 5.1 ms later, and its interrupt arrived with
    it. It then starts the graphics engines in `gfx_v9_0_hw_init`'s
    order ([gfx.cpp](gfx.cpp)), calling `logSync` before each step:
    - `SetGfxCGPG(1)` sent to the SMU, as amdgpu's `smu10_init_power_gate_state` does,
      handing graphics power gating to the RLC;
    - the GFXHUB's VMID 0, set up as the MMHUB's was;
    - amdgpu's golden graphics settings, the GRBM read timeout and VMID 0's shader
      memory configuration;
    - the RLC restarted as `gfx_v9_0_rlc_resume` does: stopped, then given its
      clear-state buffer (amdgpu's `gfx9_cs_data`, 3616 bytes), its save/restore
      machine, the CE, PFP, ME, MEC and MEC2 jump tables, the power-gating delays and
      the load balancing amdgpu enables on Raven, and started. Once the SMU has
      handed it graphics power gating (`RLC_PG_CNTL` 1), the RLC may need all of it;
      the driver leaves gating as the SMU set it;
    - the CP halted, a 16 KB `CP_RB0` ring started without a doorbell, the CE, PFP
      and ME unhalted, the clear state submitted as `gfx_v9_0_cp_gfx_start` does, and
      the MECs unhalted, as `gfx_v9_0_kcq_resume` then does. No compute queue is set
      up yet, so the MECs have nothing to do until step 14.

    It then runs amdgpu's ring test, a `SET_UCONFIG_REG` packet writing
    `SCRATCH_REG0`, enables the CP's end-of-pipe interrupt and its privileged-register,
    privileged-instruction and bad-opcode interrupts, and has the ring write three
    `RELEASE_MEM` fences, each raising an end-of-pipe interrupt, checked as SDMA's
    traps are. A failure logs the ring's pointers and the CP's stall, header and
    instruction-pointer registers twice, 10 ms apart, then the RLC's status and the
    GFXHUB's last fault. Raven2 is refused, since its RLC also needs a save/restore
    list the driver does not build.
14. Once the graphics ring's interrupts have arrived, maps the doorbell BAR (BAR 2) and
    sets up one compute queue, on the first MEC's first pipe, as amdgpu sets up its
    kernel interface queue ([compute.cpp](compute.cpp)): the doorbell aperture turned
    on (`RCC_DOORBELL_APER_EN`), an MQD built as `gfx_v9_0_mqd_init` builds one, and
    the queue's registers programmed and the queue activated as
    `gfx_v9_0_kiq_init_register` does, with the doorbell amdgpu gives its first compute
    ring. No other queue maps it, and the MECs run without a scheduler. The queue then
    writes three `RELEASE_MEM` fences, each rung through the doorbell and raising an
    end-of-pipe interrupt from its pipe, checked as before. If none arrives, the queue
    has not run, which hangs nothing, so the driver turns on the MECs' write pointer
    polling and runs the check again. A failure logs the queue's registers, the MEC's
    status and the GFXHUB's last fault.
15. Once the compute queue's interrupts have arrived, starts the frame buffer heap
    ([heap.cpp](heap.cpp)) and creates a context in it ([context.cpp](context.cpp)), as
    a client's will be. The heap is the carve-out between what firmware keeps and the
    driver's top 8 MB. Firmware keeps its scanout, sized as `gmc_v9_0_get_vbios_fb_size`
    sizes it (the first display pipe's viewport at 4 bytes a pixel, or 9 MB in VGA
    mode), and never less than the 9 MB amdgpu keeps on Raven. The context takes a VMID
    from the GFXHUB's fifteen, VMID 1 here, and page tables from the heap
    ([vm.cpp](vm.cpp)): GMC 9's four-level format as amdgpu uses it on Raven and Picasso
    (`amdgpu_vm_adjust_size(256 TB, 9, 3, 48)`, no "translate further"), each entry
    holding a physical address for frame buffer memory and a device address for system
    memory. The context enables its VMID with a depth of 3 over the
    whole 48-bit range. Its buffers are frame buffer memory from the heap, zeroed, or
    system memory allocated through the device handle in scattered pages, which the
    kernel zeroes and keeps at their addresses until the buffer is freed. As the driver's own,
    this context may take all of either heap, and its system memory is charged to the driver;
    a client's is limited as [drivers/gpu.md](../gpu.md#each-contexts-memory) describes. It maps a second compute queue's ring, writeback
    page and end-of-pipe buffer from the heap at GPU `100000000`, and two pages of system
    memory after them. Frame buffer pages are mapped uncached. System pages are mapped
    system and snooped, and the driver reads them through a write-back mapping. The
    queue, on the same pipe with the next doorbell, runs in the context's VMID; its MQD
    stays in VMID 0. Before the context is set up, the driver starts a kernel interface
    queue where amdgpu puts it: on the second MEC's second pipe, with doorbell
    0, named to the RLC in `RLC_CP_SCHEDULERS`. The queue is checked with one polled
    fence, written with `WRITE_DATA`, as amdgpu fences its kernel interface queue; nothing
    else uses the queue yet. The VMID 1 queue writes three fences through translation,
    then one to each page of system memory, then one to an unmapped page in the same
    page table. One system page is mapped MTYPE NC, as amdgpu maps clients' cached GTT
    memory, and the other MTYPE UC, as amdgpu's GART maps its own GTT memory and so its
    fences. The driver reads each page when the fence's interrupt arrives and again after
    an ordinary fence that follows it, and expects the UC fence at the interrupt and the
    NC fence only after the next fence's release has written the GPU's L2 back (see
    [Reference data](#reference-data)). Then the kernel rings run the context's work as
    they will run a client's ([submitter.cpp](submitter.cpp)): the graphics ring and the
    first compute queue, both in VMID 0, each run indirect buffers in VMID 1 that write a
    value to one address in the context, over six rounds. A submission is
    refused unless its buffer lies within one of the context's mappings. Before a
    submission, a ring whose last flush of the VMID predates a change to the context's
    page tables waits for its own earlier work and flushes the VMID itself, as
    `gfx_v9_0_ring_emit_vm_flush` does, with the invalidation engine amdgpu gives that
    ring (0 for the graphics ring, 1 for the compute queue; the driver's own flushes use
    17). The request and the wait for its acknowledgement are one `WAIT_REG_MEM`, which
    needs the CP firmware versions amdgpu checks for; the check does not run without
    them. The address is remapped to a second frame buffer page before the third round
    and back before the fourth, with no flush from the driver, so a stale translation
    would put the value in the wrong page. The fifth round, on the compute queue again,
    has nothing to flush; in the sixth the graphics ring flushes, since the compute
    queue's flush does not count for it. Each ring's fence goes to its writeback page
    in the carve-out, and when its end-of-pipe interrupt arrives the driver reports each
    finished submission as a sequence on a timeline of the context's progress page
    ([gpu/progress.h](../../user-include/gpu/progress.h)). A round passes once the page
    reports it, the value is in the page the address maps to and nowhere else, and the
    ring flushed exactly when expected.
    If every round passes, the driver checks the video engine (see
    [The video engine](#the-video-engine)), whose failure leaves only the video engine out,
    and serves clients (step 16). With `amdgpufault=1` on the
    boot command line it first has the VMID 1 queue write to an unmapped page. VMID 1 allows
    retry faults, as amdgpu does on the Raven family, but the CPC does not retry: the write
    raises one no-retry fault. The pump decodes it as `gmc_v9_0_process_interrupt` does, and
    the driver logs it with the GFXHUB's fault registers and the CPC's `CPC_UTCL1_STATUS` and
    `CPC_UTCL1_ERROR`. The fault stops the first MEC until the GPU is reset (see
    [Reference data](#reference-data)), so the driver then resets it (see
    [Resetting the GPU](#resetting-the-gpu)), has the first compute queue, on the stopped
    MEC's pipe, raise three end-of-pipe interrupts, and serves clients only if they arrive.
16. Describes the device ([info.cpp](info.cpp)) and answers `Gpu` through the
    [native GPU service](../gpuservice/README.md), whose backend here
    ([backend.cpp](backend.cpp)) speaks Mesa's amdgpu native-context protocol as
    virglrenderer's `amdgpu_renderer.c` does for a virtual machine
    ([native.cpp](native.cpp); the protocol's headers are Mesa's and libdrm's, included
    through [protocol.h](protocol.h)). A caller that arrives during bring-up waits for it;
    if bring-up stops early, every call answers `kNoCall`. Each `GpuContext` is a context
    with its own page tables. Contexts share VMIDs 2 to 15, VMID 1 staying with the check's
    queue: one takes a VMID as it submits work, from the context that has gone longest
    without submitting and has nothing in flight if none is free, and every ring flushes the
    VMID before it next runs work there (`VmidPool` in [context.h](context.h)). A context of a
    program that may open the display keeps one from the start, and two are left free for
    those. `RESERVE_VMID` has a context keep the VMID it next takes, one context at a time.
    The context is enabled with the same VMID and page tables on both
    hubs: the GFXHUB, which the graphics and compute engines reach memory through, and the
    MMHUB, which the video engine does. Its commands run in order, one submission at a
    time:
    - `QUERY_INFO` answers amdgpu's `AMDGPU_INFO_*` queries in Linux's layouts, from what
      amdgpu reads: the shader layout from `picasso_gpu_info.bin`, CU and render backend
      harvesting from the GC's registers, the graphics clock range and SMU version from the
      SMU, the PCI Express link from the function's capability, and firmware versions from
      the files' headers. `AMDGPU_INFO_SENSOR` answers the current graphics and data fabric
      clocks (`GFX_SCLK`, `GFX_MCLK`) in MHz by asking the SMU each time, as
      `smu10_read_sensor` does, and no other sensor. The SMU chooses the clocks within the
      limits under [Clock limits](#clock-limits), which put the graphics clock's floor at
      its lowest. On the laptop, presenting 60 frames a second held it at
      200 MHz; only work submitted back to back raised it (see
      [the drawing library](../../library/drawing/README.md#presenting)).
      With the video engine, `HW_IP_INFO` reports its decode ring and two encode rings (VCN
      1.0 on UVD 1.0.0, as amdgpu reports Picasso's), `FW_VERSION` its firmware's version,
      and `VIDEO_CAPS` what amdgpu's `soc15_query_video_codecs` gives for UVD 1.0.0.
      The capset is what libdrm builds from the same answers, with the
      product name from libdrm's `amdgpu.ids`, which the image installs at
      `/Desktop/Data/libdrm/amdgpu.ids`. How the answers differ from Linux's is under
      [Reference data](#reference-data).
    - `GEM_NEW` allocates from the frame buffer heap or system memory, VRAM first when both
      are allowed, within the context's limits: the heap less the share kept for the display's
      clients, and half the machine's memory charged to the context's payer (see
      [Each context's memory](../gpu.md#each-contexts-memory)). A refusal is logged with those
      figures. `createBlob` claims the
      buffer by its blob ID and gives it the resource ID later commands use. The client maps
      frame buffer memory write-combining through a physical view and system memory through
      its own pages, always write-back: the kernel maps RAM only write-back, and the GPU
      snoops system memory, so `AMDGPU_GEM_CREATE_CPU_GTT_USWC` changes nothing here.
    - `BO_VA_OP` maps and unmaps buffers in the context's 48-bit space with amdgpu's checks,
      sign-extended high addresses included, and the PTE bits `gmc_v9_0_get_vm_pte` gives
      GC 9.1: the memory type the client asks for, NC by default, UC for buffers made
      uncached or coherent, and system memory snooped. An unmapped range is free for another
      mapping at once, and its entries are cleared once the context's submissions issued
      before it have completed (see [drivers/gpu.md](../gpu.md#the-amd-native-context)). Each
      refused map or unmap is logged with its reason, since the client learns of it only as a
      context reset.
      Sparse buffers, PRT mappings, `CLEAR` and `REPLACE` are refused.
    - `CS_SUBMIT` runs up to 64 indirect buffers on the graphics ring (timeline 1), the
      compute queue (timeline 2), or, with the video engine, its decode ring (timeline 3) or
      encode rings (4 and 5), the order in which amdgpu_virtio numbers them, after waiting
      for its dependencies and for room in the ring, then writes its user fence when it
      completes. The video engine's rings take no user fence, which is refused as amdgpu
      refuses it (`no_user_fence`). It answers once the work is
      queued; the progress page reports completion. Each refused submission is logged with its
      reason, since the client sees only a failed command; radeonsi's winsys aborts the
      program on one unless its context is robust. `CREATE_CTX`, `SET_METADATA`,
      `BO_QUERY_INFO`, `RESERVE_VMID`, `SET_PSTATE` (reporting no stable power state) and
      `CS_QUERY_FENCE_STATUS` (answered without waiting out its timeout) complete the set.
    - `GpuContext.attach` gives another context's buffer a resource ID in this one, which
      `BO_VA_OP` then maps into this context's space and `BO_QUERY_INFO` describes with what
      the owner's `GEM_NEW` and `SET_METADATA` said. The memory is shared, not copied: each
      context that holds it releases it as it releases its own buffers, unmapping it and
      waiting for its own submissions, and the memory is freed when the last context or
      [channel that keeps it](../gpu.md#sharing-memory-between-contexts) lets go,
      whether or not the context that made it still exists. It stops counting against
      that context's limits once that context releases it, and its system memory stays charged
      to that context's payer until it is freed.

    A `GpuResource`'s `present` flips the pipe of the output it names, the panel's for output
    0 and pipe 1 for a lit connector's (see [Lighting a connector](#lighting-a-connector)),
    to a frame buffer blob that holds that output's mode (its size, 32-bit B8G8R8X8 or
    B8G8R8A8, or A2R10G10B10, which the pipe takes as ARGB2101010 and a flip writes into
    `DCSURF_SURFACE_CONFIG` and `CNVC_SURFACE_PIXEL_FORMAT` when it changes) at the next vertical
    sync: linear with the pipe's pitch from a 256-byte-aligned
    offset, or in one of the two layouts `capabilities` offers ([surfaces.h](surfaces.h)), in
    whole 64 KB tiles from a tile boundary. They are GFX9's `64K_S_X` tiles, compressed with DCC
    or not; a compressed blob holds the metadata the display reads too, which the present names,
    from a tile boundary, with the pitch a surface of the mode's width has (the width in whole
    512-pixel blocks). An output not lit answers `kNotReady`. A
    present in a layout the pipe does not have writes the pipe's layout registers and the
    address under its timing generator's update lock, so both change at one vertical update, as
    does every flip of a compressed surface, whose metadata's address goes with its own,
    and every flip checks the pipe's underflow status, logging an underflow. See
    [The display engine](#the-display-engine). Each pipe has a `Presenter` of its own
    ([display.cpp](display.cpp)), with that pipe's instance of every register: the panel's
    starts on firmware's surface at bind, when the driver logs the pipe's registers as firmware
    left them, and pipe 1's starts once the pipe is lit and stops, back on its CPU surface,
    before it is put out. It answers once the flip is written; its completion is on timeline 6,
    the one after the video engine's, and is reached when the pipe's flip interrupt (`HUBP<n>_FLIP`, source `0x4f` plus the
    pipe) says the blob is on the screen. One flip is in flight on each pipe at a time, so a
    present made while another is waiting waits for it. `Output.flush` copies its rectangles
    from the framebuffer callers draw into to the surface the pipe scans out, and unblanking
    copies all of it, since a caller need not flush while the screen is dark. `Output.flush`
    flips back to the CPU surface, and a blob, or everything of a context's, leaves every
    pipe before its memory is freed. A flip whose interrupt has not come after 100 ms
    completes once `FLIP_CONTROL` says it is done, with a warning. See
    [display.cpp](display.cpp). On the laptop with commit `e4d7f730`, six
    presents of two blobs in turn completed 16.6 ms apart, one a frame, each by its
    interrupt.

    A destroyed buffer's mappings go at once, and their entries and its memory once every
    submission the context had made has finished; a closed context waits the same way. A
    GPUVM fault in a context's VMID, or a packet the CP rejects on a ring it has work on,
    marks it lost, raising the response memory's `async_error` as virglrenderer does for
    any failed command, and so does a ring restarted without finishing its work. The first
    fault also logs what the context's address space has at the faulting page and the last
    changes to it that covered the page. A submission has finished once it completes, or
    once its ring has been restarted without it, by a suspend or a reset: a context whose
    work never completes, as after a CPC fault, holds its memory and VMID until the GPU is
    reset (see [Resetting the GPU](#resetting-the-gpu)).

Once it serves clients, the driver turns on the clock gating amdgpu's late init turns on for
Picasso outside the graphics and video engines ([socgating.cpp](socgating.cpp)), before the
graphics engine's and in amdgpu's order: light sleep for the PCIe interface's slave, master and
replay memories (`PCIE_CNTL2`, reached through `PCIE_INDEX2` and `PCIE_DATA2`) and for HDP's
(`HDP_MEM_POWER_LS`), then the MMHUB's address translation cache's medium-grain gating and light
sleep (`ATC_L2_MISC_CG`), with the bits that would keep its arbiter's clocks ungated cleared
(`DAGB0_CNTL_MISC2`), then the ATHUB's gating and light sleep (`ATHUB_MISC_CNTL`). It logs the
five registers before and after. `soccg=0` on the boot command line leaves them as firmware set
them. None of them is in the graphics core, so unlike the graphics engine's gating this is turned
on again after a reset. A suspend or a reset turns it off, after the graphics engine's, by writing
back what the registers held before, rather than clearing every enable as amdgpu's ungating does,
so the hubs are set up again as they were at bind.

In the laptop's Linux trace (lines 14941-14952) firmware had already turned on HDP's light sleep
and the ATHUB's gating, and amdgpu turned on the rest; `PCIE_CNTL2` goes through the index pair,
which the trace does not record. amdgpu also turned off gating firmware had turned on that
Picasso's flags leave out: the bus interface's medium-grain gating (`SYSHUB_MGCG_CTRL_SOCCLK` and
`SYSHUB_MGCG_CTRL_SHUBCLK`, lines 14933-14940) and the PSP's (`MP0_MISC_CGTT_CTRL0`, line 14943).
The driver leaves those as firmware set them.

Then the driver turns on graphics clock gating as amdgpu's late
init does on this laptop (`Graphics::enableClockGating` in [gfx.cpp](gfx.cpp)). In
RLC safe mode it clears the medium-grain gating overrides, turns on the CP's memory
light sleep and 3D light sleep, sets the CP's idle poll count to `0x00900100`, and
turns on coarse-grain gating and light sleep (`RLC_CGCG_CGLS_CTRL` `0x363f`). The
RLC's power-gating setup also sets `RLC_PG_CNTL`'s clock slowdown on power-up and
power-down (`0x00060000`), as amdgpu did right after the power-gating delays. Once
the CP runs, its context busy and empty signals are on (`CP_INT_CNTL_RING0`
`0x003c0000`), as amdgpu turns them on for an APU: they are how the RLC sees the
engine idle.

Then it lets the SMU power the graphics engine off while it is idle (GFXOFF), as
amdgpu does after its init ([gfxoff.cpp](gfxoff.cpp)).
`AllowGfxOff` (`0x07`) permits it. While it is permitted, no graphics-core register
may be touched, so `Mmio` checks every access. Before one to a graphics-core register,
it sends `DisallowGfxOff` (`0x08`) and waits for `PWR_MISC_CNTL_STATUS` to report the
engine on, as `smu10_disable_gfx_off` does. That covers every path, including
CPU-side translation flushes on the graphics hub, fault handling and diagnostics.
The driver permits it again once no graphics-core register has been touched for
100 ms, amdgpu's delay. Submissions arrive by doorbell, which wakes the engine in
hardware: before turning on the CP's idle signals, the driver switches the graphics
ring from its write pointer register to its doorbell (`Graphics::useDoorbell`,
offset `0x458` as amdgpu uses), since the RLC gates the CP once it sees it idle and a
gated CP misses register writes. For 10 s after the first
`AllowGfxOff` the driver reads `PWR_MISC_CNTL_STATUS`, which is outside the
graphics core, every 100 ms, and logs when it first finds the engine off or that it
never did, and does the same once after the first time a hold on it, such as the video
engine's, is released. A wake that finds the engine had been off is logged too.

`Gpu.powerReport`, which [gpupower](../../apps/power/gpupower.cpp) prints, says what is powered
at the moment it is asked, for telling what draws power while the processor's cores are idle: the
graphics engine on or off with GFXOFF's state and holds and the submissions pending, the video
engine on or off with its watcher, its starts and idle power-downs for clients, the submissions
pending on its rings and its two power registers, the graphics and fabric clocks the SMU reports,
with the graphics clock's range in force and how busy the SMU finds the graphics engine where its
firmware says (`GetGfxBusy`, `0x3d`, which amdgpu asks of Picasso from 4.30.59 and of Raven from
30.85.0 but never of Raven2), the [clock limits](#clock-limits) the driver gave it, how many
contexts clients hold, and how many hangs the driver has recovered from, by a reset or by killing
a context's waves. Reading it wakes neither engine.

On the HP EliteBook 745 G6 (x86_64 test build, compositor on the GPU, kept log of
2026-10-01), a temporary sampler read the status every 20 ms. The engine was off in
95% of samples over the first 15 s with the desktop idle and the screen on. While
`ui-demo` animated, it was on in every sample. With the screen blanked it was off in
every sample. If 50 wakes in a row find it on, it logs
that GFXOFF has not been seen to switch the engine off. `gfxoff=0` on the boot
command line keeps the engine powered, and skips its clock gating and the doorbell
switch too. `gfxcg=0` skips only its clock gating. After a reset, all of it stays off until
the next suspend to RAM, as `gfxoff=0` leaves it (see [Resetting the GPU](#resetting-the-gpu)).
A suspend turns power gating off before the RLC stops, as amdgpu's does, and graphics clock gating
off by writing back what the registers held before it was first turned on: amdgpu's own disable
leaves the coarse-grain overrides cleared, and a reset that started the CP again over them
failed its ring test the way a gated CP misses a write pointer moved by register.

GFXOFF powering the engine off loses the compute queue, which the driver programs through its
registers: on the laptop a client's compute work submitted after the desktop had gone idle
found the queue inactive, its registers back at their power-on values, and never ran. amdgpu
maps its compute queues through the kernel interface queue instead, and its firmware restores
them; the kernel interface queue itself survived. So the driver holds GFXOFF off, as for the
video engine, from a client submission to the compute queue until the queue has nothing pending,
and under that hold, before each submission, reads whether the queue is active and starts it
again from empty if not. `Gpu.powerReport` counts these restarts. The hold also keeps a queue
with work pending, which may be waiting rather than running, from being lost.

The check for a submission that has waited too long (1 s, every 250 ms) runs only
while one is outstanding, so an idle GPU does not wake the driver. A ring that has then
finished nothing for 2 s has the GPU reset (see [Resetting the GPU](#resetting-the-gpu)).
It reports the CP's state once per stuck submission; for the graphics ring that includes the
indirect buffers the CP is in, sampled six times 2 ms apart to tell a loop from a
stall, and the first 64 and last 16 dwords of each, read through the client's own
buffers, where a chain to the next buffer would be; the last 1024 dwords written to
the ring, less its padding; and the two things the ring itself waits on before a
client's buffers, the fence in memory and the VMID's invalidation request,
acknowledge and page table base.

SDMA's ring and writeback page, the page table and default page both hubs share, the
fill buffer, the IH's ring and writeback, the RLC's and graphics ring's buffers, the
first compute queue's ring, writeback page and end-of-pipe buffer, both compute queues'
MQDs, the kernel interface queue's ring, writeback page, MQD and end-of-pipe buffer, the page
the SMU copies its clock table to, and the video engine's memory share the 4 MB below the PSP's
region with the PSP's structures. Contexts' page tables
and frame buffer memory come from the heap.

[clearstate_gfx9.h](clearstate_gfx9.h) is Linux's, unmodified and MIT licensed, as last
changed by commit `05ec62314720` (2024-01-15) and taken from `master` on 2026-09-27.
It is listed in `tools/format.py`'s `VENDORED_FILES`.

It presents the device classes `display` and `gpu`, with [`Gpu`](../gpu.capnp) as both the
`gpu` device's interface and the display's accelerator. Bound, it keeps the Device Manager
from giving the firmware framebuffer to FirmwareFb.

Every address comes from the hardware at run time: BARs from PCI enumeration, and the
frame buffer from the memory controller's own registers. The chip table in
[registers.h](registers.h) holds only per-chip facts: register offsets and the IP
base table, taken from Linux's amdgpu, which is MIT licensed. The Raven family uses
the Vega 10 base table, as amdgpu's `soc15_reg_base_init` does. The files holding what
the driver takes from amdgpu (the register offsets, the clear state, the golden settings,
the AtomBIOS interpreter, the display engine's bandwidth calculation and the video engine's
interface) carry AMD's notice after their own header, and the image
installs those notices as `/Desktop/Licenses/amdgpu`.

QEMU emulates no AMD GPU, so this driver runs only on hardware.

## Watching the GPU

`Gpu.powerSample` gives what `gpupower watch` samples ten times a second: the graphics and fabric
clocks and how busy the SMU finds the graphics engine, as `Gpu.powerReport` gives them, whether
GFXOFF has the engine off, and for each ring clients' work runs on (the graphics ring, the compute
queue and the video engine's rings, once each has started), how many submissions it holds and
what it has done since the driver started. Each ring counts how long it sat empty, from the
interrupt that retired the last submission to the next submission, by the application whose work
that was and the one whose submission ended the stretch, with how many lasted under 0.1, 0.5, 1,
2, 5, 10 and 20 ms; and how many submissions each application made and how long they held the
ring, each from reaching its head to retiring. Applications are named as each context's client was
when it made the context, and the driver's own work by an empty name. A stretch is counted once it
ends, and the one under way is given apart, so a watcher can tell idle time within its own window.
A stretch the device spent suspended or resetting is not counted.

`gpupower watch [seconds]` prints the clocks, load, the graphics ring's idle time and package power
for each second, with how many submissions each other ring ran, how long they took on average and
how much of the second they held it. A video decoder makes one submission a frame, so the video
decode ring's figures are how long the engine took to decode each frame. Then it prints how the
clocks were spread, and for each ring that ran anything, the stretches that ended while it watched
by the two applications on either side, and each application's work. Idle time is as the driver
sees it, from handling the interrupt to taking the next submission, so the GPU sits idle a little
longer than it counts.

The device presents the [`sensors` class](../sensors.md) as well, with the chip's temperature, which
is the processor's and the GPU's both. It is read from `THM_TCON_CUR_TMP`, decoded as Linux's
k10temp decodes it. There is none while the device is suspended or being reset. Picasso's SMU gives
the driver no power or voltage to report.

## Clock limits

The SMU picks the graphics, data fabric, SoC and video engine clocks itself. The driver gives it
the floors and ceilings of amdgpu's automatic performance level (`smu10_dpm_force_dpm_level` with
`AMD_DPM_FORCED_LEVEL_AUTO`), in the same order ([smu.cpp](smu.cpp)):

| Message | Limit | Value |
|---|---|---|
| `SetHardMinGfxClk` (`0x31`) | graphics floor | `GetMinGfxclkFrequency`'s answer |
| `SetHardMinFclkByFreq` (`0x12`) | data fabric floor | its slowest level, or the panel's floor if higher |
| `SetHardMinSocclkByFreq` (`0x21`) | SoC floor | its slowest level |
| `SetHardMinVcn` (`0x10`) | video engine floor | `SMU10_UMD_PSTATE_MIN_VCE` |
| `SetSoftMaxGfxClk` (`0x30`) | graphics ceiling | `GetMaxGfxclkFrequency`'s answer |
| `SetSoftMaxFclkByFreq` (`0x33`) | data fabric ceiling | its fastest level |
| `SetSoftMaxSocclkByFreq` (`0x32`) | SoC ceiling | its fastest level |
| `SetSoftMaxVcn` (`0x34`) | video engine ceiling | `SMU10_UMD_PSTATE_VCE` |

The fabric's and SoC's levels come from the SMU's clock table (`TABLE_DPMCLOCKS`), which it
copies to a page of the driver's work region on `SetDriverDramAddrHigh`, `SetDriverDramAddrLow`
and `TransferTableSmu2Dram` (`0x1a` to `0x1c`), as `smu10_copy_table_from_smc` has it do. The
driver logs the table's levels. If the SMU does not answer OK, or the table comes back empty, it
uses amdgpu's built-in levels instead: fabric 400 to 1200 MHz, SoC 478 to 722 MHz. amdgpu takes
a clock's first and last levels; the driver takes the slowest and fastest that are not empty,
which are the same for a full table in order. The panel's fabric floor is the one
`Panel::restoreEngine` asks for, as `rv1_update_clocks` does.

The driver reads the table and sends the limits once bring-up's checks are done, as amdgpu's late
init does, whether or not the engines started, and sends them again after waking and after a
reset, as amdgpu's resume does (see [Waking the engines](#waking-the-engines)). amdgpu also sends
them whenever the display configuration changes, which here happens only on waking. As amdgpu
does, the driver sends none to SMU firmware whose version reads below `001e3700` (the laptop's
reads `041e5d00`), and tells the SMU nothing when the machine moves between AC and battery:
amdgpu's `notify_ac_dc` has no SMU 10 implementation. Stopping the video engine lowers its
ceiling for a moment (see [The video engine](#the-video-engine)). `gpupower` reports the limits.

On the laptop the SMU answers every limit OK, and its range in force is the full one, on AC and
on battery. The firmware tells the SMU itself which the machine runs on: every evaluation of the
AC adapter's `_PSR` calls `ALIB` function 1, which sends the SMU's other mailbox `0x18` on AC or
`0x19` on battery, so under Linux it is in the same state. On battery the SMU kept the graphics
clock at its floor for the first several seconds of load in every run measured, and held it high
only when the engine had few idle stretches as long as a refresh. Chromium drawing a WebGL page
into a window had about two such stretches a second while the compositor answered a commit only
once its frame was on the screen: it waited for a swapchain image to come free, and never got a
high clock. Giving it a fourth image, to draw ahead while it waited, got one, which is what
answering when the frame is drawn does with three
([Backends](../../services/windows.md#backends)). The same page on battery, sampled ten times a
second for 20 s by a temporary build (2026-11-11):

| | Graphics clock | Busy | Idle from the compositor's pass to Chromium's next work | Package power |
|---|---|---|---|---|
| Three images | 200 to 870 MHz, mean 557, never held | 94% | 39 times, mean 9.8 ms | 11.2 W |
| Four images | 200 MHz for 4 s, then about 1100 MHz | 95% | 9 times, mean 10.9 ms | 15.0 W, 17 to 20 W once fast |
| Linux (Omarchy, kernel 7.2.5) | 200 MHz for 6 s, then about 1070 MHz | 99% | not measured | about 20 W once fast |

Both DesktopOS rows answered commits once their frames were on the screen. On AC the SMU
held about 1000 MHz with three images.

## The video engine

The video engine is VCN 1.0 ([vcn.cpp](vcn.cpp)), which decodes and encodes video; what it can
decode and the plan for programs to use it are in [drivers/video.md](../video.md). A processor
inside it, the VCPU, runs firmware the PSP loads and serves three rings: a decode ring, driven
by a ring buffer controller with packets that write the VCPU's command registers, and two encode
rings of the firmware's own commands. It reaches memory through the MMHUB. The driver drives it
as `vcn_v1_0.c` does on Picasso, in static power gating mode with medium-grain clock gating.

Its memory is in the last megabyte of the driver's 4 MB, above the firmware staging area, which
waking reloads firmware through: the VCPU's 128 KB stack and 512 KB context, a 4 KB ring each, a
page of fences, and what the check below uses. The JPEG decoder's ring is set up over a page of
its own, as `jpeg_v1_0_start` sets it up, and never used.

Once the graphics and compute rings' checks have passed, the driver, calling `logSync` before
each step:

1. Clears the VCPU's stack and context, as `amdgpu_vcn_resume` clears them at init, then sends
   the SMU `PowerUpVcn` (`0x0c`) and starts the engine as `vcn_v1_0_start_spg_mode`
   does: its tiles powered on, clock gating overridden, its memory interface set up, the
   VCPU's three cache windows pointed at the firmware where the PSP put it, the stack and the
   context, the tiling configuration (`GB_ADDR_CONFIG`) given to each unit, the registers an
   indirect buffer may write limited, and the VCPU taken out of reset. It waits up to a second
   for the VCPU to report idle, resetting it again up to ten times, then starts each ring from
   its first dword.
2. Tests each ring as amdgpu does: the decode ring writes `UVD_SCRATCH9`, and each encode ring
   runs an `END` command, which must move its read pointer.
3. Runs amdgpu's indirect buffer tests, each in VMID 0 from a buffer in the carve-out, with a
   fence and a trap after it: the decoder creates a session for a 1920x1088 stream from a
   message in memory and destroys it, and then each encoder initializes a session and closes
   it. Each must raise its trap's interrupt (IH client `0x10`, source 124 for the decode ring
   and 119 and 120 for the encode rings) and write its fence within a second. An encoder's
   indirect buffer is as long as its three packets, 13 dwords, as amdgpu's is; the encoder
   parses all of the length it is given as packets.
4. Makes a submitter for each ring, which clients' work then goes through, on the MMHUB with
   the invalidation engines amdgpu gives the rings there (1 for decode, 4 and 5 for encode),
   and runs the same sessions in the check's context, VMID 1, from buffers it maps there, as
   a client's submissions run. Before each ring's first submission the driver flushes VMID 1
   on the MMHUB itself, through the hub's registers, rather than having the ring do it as
   `vcn_v1_0_dec_ring_emit_vm_flush` and `vcn_v1_0_enc_ring_emit_vm_flush` do: on the laptop
   the VCPU never finished a register command (see below). Each must complete on the context's
   progress page with no fault.
5. Stops the engine as `vcn_v1_0_stop_spg_mode` does, once its memory traffic has drained, and
   sends the SMU `PowerDownVcn` (`0x0b`), as amdgpu does once the engine has been idle for a
   second; then runs the same sessions in VMID 1 again, the first submission powering the engine
   up and starting it as a client's does (below), and powers it down once more. This runs
   before GFXOFF is first allowed, so it does not check holding GFXOFF off.

A failure of the decoder's logs the engine's state and the MMHUB's last fault, powers the engine
down, and leaves the driver without it; the rest of the GPU is served as before, and
`QUERY_INFO` reports no video engine. A failure of an encoder's, after the decoder's have passed,
logs the same and the encode ring's commands from where it stopped reading, then starts the
engine again and leaves it decoding alone: `QUERY_INFO` reports the decode ring and no encode
rings, and encode capabilities of none.

Clients then reach its rings through the native context (step 16). The engine is powered up
and started at the first submission to any of them, as `vcn_v1_0_ring_begin_use` does: GFXOFF
held off first, as amdgpu holds it off while the engine runs on Raven, then `PowerUpVcn` and the
start, with the stack and context as the firmware left them, as amdgpu keeps them across power
gating and restores them after a suspend, and each ring's next use of a VMID is preceded by the
driver's flush of it. Once none of the three has had work pending for a second (`VCN_IDLE_TIMEOUT`), the
engine is stopped and powered down and GFXOFF let go, and a suspend does the same after the
rings have drained. A start that fails refuses the submission, which the client sees as a
failed command. A GPUVM fault in a client's VMID on the MMHUB marks it lost as one on the GFXHUB
does, and `GPUVM_FAULT` names the MMHUB (hub 8) for it. The check's power-up in step 5 and
the first client's are logged, and so is the first power-down after a second idle, with
`UVD_POWER_STATUS` and `UVD_PGFSM_STATUS`, which answer while the engine is down; later ones
are logged at debug.

Stopping the engine is preceded by `SetSoftMaxVcn` (`0x34`) with amdgpu's
`SMU10_UMD_PSTATE_MIN_VCE`, which lowers the ceiling on the engine's clocks, and followed, after
`PowerDownVcn`, by the same message with `SMU10_UMD_PSTATE_VCE`, the ceiling of amdgpu's automatic
level (see [Clock limits](#clock-limits)). amdgpu sends the message only with a performance
level's other limits, not around the engine's stop. While a client
decodes, the SMU sometimes holds the data fabric at its fastest clock, ignoring
`SetSoftMaxFclkByFreq` and `SetHardMinFclkByFreq`, and a stop during such a hold leaves it in
place, with the engine off, until some later decoding ends it.

On the laptop (production build, Chromium playing local video through VA-API, read with
`gpupower` and `battery --package`, 2026-11-09), such a stop left the fabric at 1200 MHz and the
idle package at about 5.5 W rather than about 2 W, with the graphics and video engines off and the
cores near zero. A temporary probe that also capped the fabric at 933 MHz found it held at 10 of
17 stops, and each time it was released as soon as the clocks' ceiling was lowered. With the
ceiling alone, after a Chromium session, the fabric read 933 MHz, the package just over 2 W, and
playback looked right. Why the hold outlives `PowerDownVcn` is not known.

The start and stop follow the laptop's Linux trace (see
[Reference data](#the-video-engines-start)) register for register.

On the laptop on 2026-11-07, in the production build of `870e87a1`, the engine started in
10 ms, its three rings passed their tests, and the decoder created a session and destroyed it,
each trap arriving about 3.8 ms after its submission. The first encoder's initialization, given
its 13 dwords and three of zeros as one 16-dword indirect buffer, never finished: the ring's
read pointer stayed at the indirect buffer's command and no fault was raised, so the driver,
which then dropped the whole engine, served no video. With 13 dwords, in `1c9f00528`, both
encoders initialized and closed their sessions. The decoder's first submission in VMID 1 then
stalled at the first command of its flush, a `VCN_DEC_CMD_WRITE_REG` of the MMHUB's table base.
Submitted alone in VMID 0, as amdgpu words it, a `WRITE_REG` of `UVD_SCRATCH9` stalled the same
way, while an empty submission completed: the VCPU never finished the command,
`UVD_GPCOM_VCPU_CMD` reading `80000009` and `UVD_STATUS` `00010027`. Why is not known; amdgpu
issues the same words with the firmware these runs used, version `0310f000`. The driver flushes the video rings' VMIDs itself,
and with `ee297a8bd` every check passed there: in VMID 1 the decoder created and
destroyed a session in about 3.6 ms each, and the first encoder initialized one in 4.8 ms and
closed it in 0.9 ms, each ring's first submission after the driver's flush.

The engine was then powered down, and in the production build of `50d94e40b` a client's first
decode submission, minutes later, powered it up again with the stack and context cleared, as
every start then had them. The VCPU never reported idle, through ten resets: `UVD_STATUS` read
`00000004` where the first start had read `00000002`, with the tiles powered as then
(`UVD_POWER_STATUS` `00000902`, `UVD_PGFSM_STATUS` `002aaaa0`), so the submission was refused.
amdgpu clears them only at init, and the Linux trace started the engine once. The driver
keeps them after the first start, and checks a second start at bring-up (step 5). With
`e9bc47e0d` the check's second start powered the engine up in 11 ms, and FFmpeg decoded
through it (see [drivers/video.md](../video.md#phases)).

With `4378800eb`, on 2026-11-07, FFmpeg's check kept the engine powered from its first decode
to its last, and a second later it powered down with its tiles off (`UVD_POWER_STATUS`
`00000901`, `UVD_PGFSM_STATUS` `002aaaaa`, as before the first start); the graphics engine
switched off (GFXOFF) 200 ms after the video engine released it. `battery --package --sample 10`
read 2.48 W before the check and 2.43 W 15 s after it.

## The other connectors

Besides the panel, the video BIOS's display object table names the connectors the board wired
(`VideoBios::displayPaths` in [vbios.cpp](vbios.cpp)); on the laptop, three DisplayPort paths, the
first of them the HDMI port (see [The HDMI port](#the-hdmi-port)). Where the table is version 1.4,
each path's encoder may have a capability record, which says whether the board qualified
DisplayPort's HBR2 and HBR3 rates on it and whether its connector is USB-C; without one, a path
takes up to HBR3, as amdgpu's DCN 1.0 link encoder does. Once the video BIOS is read, the driver
logs each with its UNIPHY, hot plug pin, DDC line and encoder capabilities, switches its hot plug
pin on if firmware left it off, gives it amdgpu's connect filter, and points its AUX channel at
its hot plug pin (`dcn10_aux_initialize`); it also warns if firmware left a timing generator other
than the first running. A DisplayPort connector's AUX PHY settings (`AUX_DPHY_TX_REF_CONTROL` and
`AUX_DPHY_TX_CONTROL`), which amdgpu does not write, are recorded as firmware left them and
written back with the rest after waking or a reset, as the panel's are. The display reports each connector as an output after
the panel's, numbered from 1 and named as Linux names them, `DP-1` for the HDMI port
([connectors.cpp](connectors.cpp)).

Once the IH takes interrupts the driver reads every pin and arms its interrupt for the opposite of
what it shows. Waking or a reset loses the pins' settings: the driver puts them back and waits
50 ms before reading the pins, since a pin reads what is connected only once it has been high for
its connection timer since it was enabled, and a display that stayed plugged in raises no
interrupt. Read at once, the laptop's monitor read as gone after every suspend (2026-11-17). The pump
acknowledges a hot plug interrupt (client DCE, source 9, the pin from 0 in the first data word)
and arms the opposite edge at once, as amdgpu's handler does, so the pin's level does not raise
it again, then reads the connector again in a task of its own.

Reading a connector with something plugged in goes through its DDC line and the display engine's
I2C engine ([ddc.cpp](ddc.cpp)), in the register sequence amdgpu used in the laptop's trace: a
DisplayPort connector's dual-mode adaptor identification, the 32 bytes at address 0x40
([dualmode.h](dualmode.h), checked by the `DisplayPort dual-mode adaptors` host test), then the
EDID's base block and first extension at 0x50, each read tried again once after 100 ms if it
fails. A DisplayPort connector with no adaptor has a DisplayPort display, read over its AUX
channel ([DisplayPort displays](#displayport-displays)). Each change is logged, as `DP-1: DELL
U2515H (DEL-D070-...), 553x311 mm, preferring 2560x1440 at 59.950 Hz through Parade PS8209, a type
2 HDMI adaptor passing up to 600 MHz.`, and the display's generation moves. A connected display's
modes are its EDID's detailed timings, preferred first, without interlaced ones, those faster than
its adaptor passes, those larger than 3840x2160, over TMDS, those faster than its EDID's HDMI
vendor blocks say it takes and those past 340 MHz where the HDMI Forum's block does not say it has
SCDC, and over DisplayPort, those its link does not carry (`offeredModes` and `routeFor` in
[display.cpp](display.cpp)). Each says whether it can be lit in [HDR](#hdr).

Starting with a laptop's lid closed, firmware lights a monitor on the first pipe instead of the
panel, which it leaves dark. The driver tells this by the connector whose UNIPHY's DIG is enabled
and fed from the first timing generator (`Connectors::litOnFirstPipe`) where the panel's is not:
output 0 is then that display, described by its connector and EDID and not as built in, with the
pixel clock of the EDID's timing that matches the timing generator's totals, since its clock is
the PHY's PLL rather than the DP DTO; and the connector's own output is not offered besides. At
the end of bring-up the driver lights the panel there in the monitor's place, and the monitor is a
connector's display like any other ([Starting with the lid closed](#starting-with-the-lid-closed)).

The `displays` command lists what the driver reports. The reads poll the I2C engine with short
sleeps on the driver's one thread, which holds everything else it does for about 30 ms a display.
EDID blocks past the first extension, which need the E-DDC segment pointer, are not read. On the
laptop on 2026-11-16, the Dell U2515H on the HDMI port was listed with its EDID and modes, and
unplugging and plugging it back in were each seen.

## DisplayPort displays

A DisplayPort display is read over the connector's AUX channel, through the same engine the panel's
uses ([aux.cpp](aux.cpp)), as amdgpu's `retrieve_link_cap` reads it: `SET_POWER` asked up to ten
times a millisecond apart, since a sink told to sleep takes that long to answer
(`wake_up_aux_channel`); the receiver capability field at 000h, with DisplayPort 1.3's extended
field at 2200h in its place where 00Eh says there is one, since a DisplayPort 1.4 sink says HBR2
in the first for older sources and its fastest rate in the second; `SINK_COUNT`; for a branch
device that describes its downstream ports, the first port's limit on the TMDS clock it sends;
and the EDID's base block and first extension over I2C at 0x50, unless a branch device has no
display behind it. The arithmetic is in [dpcd.h](../displayport/dpcd.h), checked by the `DisplayPort link choices`
host test ([dpcd_test.cpp](../displayport/dpcd_test.cpp)). A display's link is at most its DPCD's lanes at the
slower of its DPCD's rate and the path's (The other connectors), and its modes are those that link
carries at 24 bits a pixel and a branch device's port passes. Such a display is logged as `DP-2:
... over DisplayPort (DPCD 1.2, 4 lanes at HBR2, enhanced framing, TPS3)`.

### Training a link

The panel's link and a DisplayPort display's are trained alike ([dplink.cpp](dplink.cpp)), as
amdgpu's `perform_link_training_with_retries` trains an 8b/10b link without repeaters: the DP
encoder set for the lanes, the PHY started at the link's rate through the transmitter table, the
sink woken (`SET_POWER` D0), the link's rate, lane count, framing and downspread written, then
clock recovery on TPS1 from swing and pre-emphasis 0, following the sink's requests at the
highest any lane asks for, and channel equalization on TPS4, TPS3 or TPS2, the fastest the sink
takes, each lane's drive set through the transmitter table's `SETUP_VSEMPH` as amdgpu does. The
waits between are the sink's `TRAINING_AUX_RD_INTERVAL` from DPCD 1.2, and amdgpu's 100 and 400
us otherwise. A failure is told apart as amdgpu's is: clock recovery failing on lane 0, lane 1 or
lanes 2 and 3; equalization failing, or losing some lanes' clock or all of it; or the sink going
away, which the AUX channel reports as its hot plug detect falling. Once trained, the link sends
idle patterns until a stream is unblanked on it. A training is tried up to four times at one
link, each after stopping the PHY and a longer wait.

### Verifying and lighting a link

Once the driver can light connectors, a DisplayPort display it has not trained since its connector
last changed is trained from its fastest link down, as amdgpu's `dp_verify_link_cap` does when it
detects one (`AmdDisplay::verify`, `PipeLighting::verifyLink`): the link encoder initialized as
`dcn10_link_encoder_hw_init` does, then a training at each link in turn, from the fastest falling
back as `decide_fallback_link_setting` does for the way the last failed (clock recovery failing on
lanes 2 and 3, as a USB-C dock keeping those lanes for USB makes it, goes down to RBR and then to
two lanes at the fastest rate), until one trains and keeps its lock for a millisecond after; the
link is then stopped and the sink told to sleep. Its modes are then those the link that trained
carries, and none if no link trained. It is not trained while lit, or while firmware shows it on
the first pipe, and a mode it is asked for before it was trained is refused if the link that then
trains does not carry it, after which the outputs' generation moves with the shorter list. Each
verification is logged, as `DP-2: its link trained at 2 lanes at HBR2 (of 4 lanes at HBR2) in 40
ms.`

A DisplayPort display is lit on pipe 1 as an HDMI one is ([Lighting a
connector](#lighting-a-connector)), at the slowest link within the one that trained that carries the
mode, counting up lanes at each rate before the next rate, as `decide_dp_link_settings` chooses,
with these parts in place of HDMI's, as `core_link_enable_stream` has them for a single stream: the
timing generator's DP DTO at the pixel clock over the DP reference clock the panel's uses, through
the video BIOS's pixel clock table, as `dce112_program_pix_clk` sets it; the output formatted with
dynamic expansion, as `opp1_set_dyn_expansion` gives DisplayPort; then the link encoder initialized,
the stream encoder's attributes for the mode, the link trained with amdgpu's 0.5% downspread and
enhanced framing whatever the sink says, as `decide_8b_10b_training_settings` has them, up to four
times without falling back, the DIG fed from the stream encoder, and the stream unblanked with its
M/N ratio. No audio is set up. Blanking the output stops the stream at a vertical blank, tells the
sink to sleep and stops the PHY; unblanking trains the link again and unblanks the stream. Putting
the display out does the same before the pipe's timing goes, and leaves the DP DTO alone, as
`dce110_clock_source_power_down` does. Where firmware lit a DisplayPort display on the first pipe
when the machine started with the lid closed, putting it out for the panel goes the same way, the
DIG's mode saying which. After lighting, the driver logs the DTO's registers and the sink's lane
status. On the laptop on 2026-11-18, a Lenovo T32p-20 on the USB-C port (DP-3, UNIPHY D) trained at
two lanes at HBR2, as under Linux, and lit at 3840x2160 and 30 Hz in RGB, with its link's lanes
locked and aligned, and lit again after being unplugged and plugged back in.

Where no link within the one that trained carries a mode in RGB, a display whose EDID says it takes
YCbCr 4:2:2 is sent that instead, at 8 bits a component and 16 a pixel, as amdgpu's
`create_validate_stream_for_sink` falls back to it for a DisplayPort link that lacks the bandwidth
(`streamFor` in [stream.h](stream.h)): the output pipe's encoding set to 4:2:2 with subsampling mode
2 and its dithering's RGB randomness off (`opp1_set_pixel_encoding`), the DPP's output matrix
amdgpu's BT.709 limited-range one, and the stream encoder's `DP_PIXEL_FORMAT` and MISC0 saying so.
Those are the values amdgpu wrote on 2026-11-18 for a Lenovo T32p-20 on the laptop's USB-C port,
which says it takes two lanes at HBR2 there: 3840x2160 at 60 Hz
(533.25 MHz) needs 1600 MB/s in RGB and 1067 MB/s in 4:2:2, and the link carries 1080 MB/s. The
modes offered are those that fit either way. In [HDR](#hdr) each is tried at 10 bits a component
first. amdgpu tries RGB at 6 bits a color before 4:2:2 and
then YCbCr 4:2:0 for a mode the EDID allows in it; neither is done here.

### Short pulses

A DisplayPort sink pulses its hot plug pin briefly (IRQ_HPD) to ask for attention, which the
display engine raises as the pin's RX interrupt: the same IH source as the pin's, with the pin
plus 6 in the entry's first data word. The driver enables it for each connector with a
DisplayPort display and handles it as amdgpu's `dc_link_handle_hpd_rx_irq` does
(`Connectors::shortPulse`): it reads `SINK_COUNT`, `DEVICE_SERVICE_IRQ_VECTOR` and the lanes'
status, writes back any service requests to acknowledge them, and logs them. Where a branch
device's count of displays behind it changed, as when a monitor is plugged into a USB-C adaptor
already in the port, the connector is read again as for a hot plug. Otherwise, where the lanes the
sink was told of have lost clock recovery, equalization, symbol lock or alignment
(`dp_parse_link_loss_status`), and the display is lit with its link on and still lost once nothing
else is changing, the link is stopped and started again as blanking and unblanking do
(`dc_link_dp_handle_link_loss`). A sink's other requests, such as automated tests, are not acted
on.

### USB-C

A laptop's USB-C port carries DisplayPort in its alternate mode. The driver takes the port's power
delivery controller, which firmware runs, to agree the mode with the display or dock, set the
port's lanes and raise the path's hot plug pin on its own, as amdgpu takes it to on DCN 1.0, so
the port is a DisplayPort connector like any other; the driver does not talk to the controller.
On the laptop that held (2026-11-18): the video BIOS marks UNIPHY C and D (DP-2 and DP-3) as USB-C,
and a monitor on the USB-C port appeared on DP-3, with the same two lanes the monitor gives Linux. A dock or adaptor that keeps two of the four lanes for USB leaves
two lanes for DisplayPort, though the display behind it says four.

## Lighting a connector

`Display.configure` lights a connector's display through pipe 1, the second of the display
engine's four, as amdgpu lit the laptop's HDMI monitor ([pipe.cpp](pipe.cpp)), at any mode the hub
can fetch beside the panel's ([Working out a schedule](#working-out-a-schedule)); a mode it cannot
answers `kNoCall`. The output's framebuffer is a RAM pageset sized for 3840x2160 and costing memory
only as it is written; `flush` copies into a surface from the frame buffer heap that the pipe scans
out, linear 32-bit with rows on 64 pixels, as the panel's output copies into firmware's scanout.
Once lit, the pipe's `Presenter` flips it to presented blobs, shows its cursor (whose deadlines the
schedule sets) and blanks it as the panel's does, timing generator first.

Lighting is amdgpu's sequence from the console capture (The HDMI port), with the pipe's instance of
every block: the SMU told of two displays, and given the data fabric's and display controller's
floors, the display clock and the deep sleep floor the schedule asks for (for the laptop's monitor,
the lowest levels, 246 MHz and 17 MHz); the hub's watermarks; for a display that takes sound, its
audio ([HDMI audio](#hdmi-audio)); the timing generator's clocks, the UNIPHY's PLL through the video
BIOS's pixel clock table, the timing (worked out from the EDID as `optc1_program_timing` does) and
the generator started black; the stream encoder on it, the DIG of the connector's UNIPHY as amdgpu
prefers it (DIG 1 for the HDMI port), the DIG in HDMI mode, the video BIOS's encoder setup, HDMI's
General Control packet and an AVI InfoFrame in its first generic packet ([modeset.h](modeset.h)),
then the PHY through the transmitter table's enable; and under the timing generator's update lock,
the pipe's power domains, its hub with the schedule's requests and deadlines and the first pipe's
system aperture, its DPP's format and bypasses, its MPCC into output pipe 1, the surface, and the
picture unblanked. A few frames later the driver logs how many went out and whether the pipe
underflowed.

A mode whose pixel clock is past 340 MHz, such as 3840x2160 at 60 Hz, is HDMI 2.0's. The stream
encoder scrambles it, with the clock channel at a quarter of the character rate
(`HDMI_DATA_SCRAMBLE_EN` and `HDMI_CLOCK_CHANNEL_RATE`, as
`enc1_stream_encoder_hdmi_set_stream_attribute` sets them), and before the PHY starts, the sink is
told to expect it through its SCDC registers at I2C address 0x54 on the DDC line, as amdgpu's
`write_scdc_data` does: the source's version where the sink's is 1, then the TMDS configuration
(`Pipe::setUpSink`). Below 340 MHz the configuration written is plain. Without this a Lenovo
T32p-20 at 3840x2160 and 60 Hz (533.25 MHz) lit, then dropped its hot plug pin and came back,
over and over; with it, the Lenovo lit at that mode and stayed lit (2026-11-17).

Blanking the output (`Output.blank`) stops the link behind the black, as amdgpu's DPMS off does,
so the display can go into standby, as the panel's backlight goes off: AVMUTE until the sink has
seen it, the DIG let go of its front end, and the PHY off through the transmitter table, with the
pipe left running (`Pipe::stopLink`). Unblanking starts the PHY again, connects the front end and
lifts the mute before the picture is unblanked (`Pipe::startLink`).

Putting a display out is amdgpu's unplug: black and the MPCC out of the output pipe, the fetch
blanked, the pipe's clocks off and its domains gated, AVMUTE for two frames, the packets stopped,
the PHY through the transmitter table's disable, the timing generator stopped, the PLL powered down
through the pixel clock table, and the display count, display clock and watermarks back to what
the panel alone had. A display that goes away, or is replaced by another, puts its output out. A
suspend puts every lit connector's display out, keeping its output's mode, and waking lights it
again if the same display is still there.

The video BIOS calls were checked before the laptop ran them, with
[atom_replay.cpp](atom_replay.cpp) (`atom-replay`, built for the build machine): the laptop's own
image run through this driver's interpreter against registers replayed from the console capture
wrote the same registers with the same values, in the same order, as amdgpu's calls did. With
`gpu-data/normal/vbios.rom` and the decompressed `run1-console` traces:

| Call | Trace and lines | Table and parameters |
|---|---|---|
| The pixel clock, 2,415,000 × 100 Hz on PHY PLL 1 (`ATOM_COMBOPHY_PLL1`) for timing generator 1 | probe, 30990-31154 | 12 `0024d998 00031e15 00000001` |
| The encoder table's stream setup for DIG 1, HDMI, 4 lanes | probe, 31214-31222 | 4 `04030f01 00005e56` |
| The transmitter table's enable for UNIPHY B, HDMI, hot plug pin 2 | probe, 31277-31375 | 76 `04030101 00005e56 00130002` |
| Its disable | hotplug, 27362-27412 | 76 `04030001 00005e56 00130002` |
| The PLL powered down: no clock or timing generator, `FORCE_PROG_PPLL` | hotplug, 32111-32195 | 12 `00000000 01000015 000000ff` |

The `AMD GPU mode arithmetic` host test checks the timing and the AVI InfoFrame against what amdgpu
wrote for the monitor and the panel, the panel's DisplayPort stream attributes
([Starting with the lid closed](#starting-with-the-lid-closed)), and what [HDR](#hdr) adds.

A DisplayPort display's parts differ ([Verifying and lighting a
link](#verifying-and-lighting-a-link)). Only pipe 1 is used, so one connector is lit at a time.
On the laptop (2026-11-17) the Dell lit at its preferred mode, with
the schedule amdgpu wrote for it, which is the one the calculation gives, and showed the
compositor's desktop, drawn on the CPU and on the GPU, its tiled frames flipped onto pipe 1 with the
cursor; so did a Lenovo T32p-20 at 3840x2160 and 60 Hz.

## HDMI audio

A connector's display is given sound where its EDID says it takes some ([audio.h](audio.h)):
the short audio descriptors of a CTA-861 extension of revision 3 or later, as amdgpu reads
them, or where the extension says the display takes basic audio and lists no LPCM, basic
audio's two-channel LPCM at 32, 44.1 and 48 kHz in 16 bits, which amdgpu would leave silent.
The display engine has an audio endpoint for each DIG, and the GPU's HDA codec presents each as
a pin ([HDMI and DisplayPort](../hda.md#hdmi-and-displayport)): DIG 1, which pipe 1 lights
through, has endpoint 1, the codec's pin `0x5`, as amdgpu paired them for the laptop's monitor.

Lighting gives the display its sound in the order amdgpu did for that monitor (the console
capture's probe trace, lines 30754-30960 and 31666-31673; see [The HDMI port](#the-hdmi-port)),
before the timing generator starts:

- the endpoints' shared rates (32, 44.1 and 48 kHz) and power states, as `dce_aud_hw_init`
  writes them through the first endpoint, and firmware had already set them on the laptop;
- the audio DTO (`dce_aud_wall_dto_setup`), fed from the pipe's timing generator, generating
  24 MHz against the pixel clock: phase 240,000 and module the pixel clock, both in 100 Hz;
- the stream encoder (`enc1_se_hdmi_audio_setup`): the audio formatter's clock, its audio delay,
  channel status numbering left 1, right 2 and the rest 3 to 8, clock regeneration packets sent
  as needed with N and CTS for 32, 44.1 and 48 kHz (amdgpu's table for the clocks it lists,
  otherwise HDMI's 4096, 6272 and 6144 with the clock in kHz as CTS, which the hardware's
  measured CTS replaces), the endpoint as the formatter's source, and the channels the speaker
  allocation takes;
- the endpoint (`dce_aud_az_configure`): the speaker allocation over HDMI, a descriptor for each
  coding type it has one for, LPCM's rates limited to what the timing's blanking carries
  (`check_audio_bandwidth_hdmi`), whether eight channels at 192 kHz would fit, the HDMI block's
  latencies, and the display's manufacturer, product and name, which the codec reports as the
  output's name.

Starting the stream powers the DIG's HDMI packet memory, which the AVI and audio InfoFrames and
the audio samples are sent from. The laptop's firmware forces every DIG's off in
`DIO_MEM_PWR_CTRL`, and amdgpu's `dcn10_init_hw` turns them all on ("power AFMT HDMI memory");
the driver turns on only the lit DIG's, and puts the old setting back when the stream stops.
Left off, every audio register still reads as amdgpu sets it, the formatter takes the codec's
samples and the picture shows, but the display plays nothing.

Once the PHY is on, the SMU is sent `SetRccPfcPmeRestoreRegister`, as amdgpu sends it before
every enabling of an audio endpoint (`rv1_enable_pme_wa`); the endpoint is enabled, which the
codec sees as the display arriving; and the formatter lets samples through. The audio InfoFrame
is sent from what the codec sets, as amdgpu's stream attributes already asked. Stopping the link, to blank the display or put it out,
holds samples back and stops the formatter's clock before the PHY goes, then disables the
endpoint, so the codec no longer offers the display; starting the link enables both again.

The `AMD GPU HDMI audio` host test ([audio_test.cpp](audio_test.cpp)) checks the arithmetic
against every value amdgpu wrote for the Dell. On 2026-11-17 an LG TV on the laptop's HDMI port
played sound at 3840x2160 and 60 Hz, from `sound-tone` and from Chromium.
[tools/capture-hdmi-audio-linux.sh](../../tools/capture-hdmi-audio-linux.sh) dumps, under Linux,
the registers and endpoint indices to compare against, and traces the codec's commands. A DisplayPort display's sound, which travels in
secondary data packets, is not set up, and the one audio DTO serves the one connector lit at a
time.

## Starting with the lid closed

Where firmware left the panel dark and lit a monitor on the first pipe
([The other connectors](#the-other-connectors)), `Panel::attach` takes the panel as dark, knowing
only where the board wired it, and the driver refuses to suspend or reset while it stays so. Once
bring-up has the interrupts and the SMU's clock limits, the driver (`lightDarkPanel` in
[amdgpu.cpp](amdgpu.cpp)):

1. Wakes the panel (`Panel::wake` in [panel.cpp](panel.cpp)): the PHY's `INIT`, the AUX channel's
   and DIG's hot plug pin, the pin switched on if firmware left it off, the panel's power on and
   its hot plug detect awaited, then over AUX its DPCD's capabilities, its eDP revision and its
   EDID. Its mode is the EDID's preferred timing, and its link the most lanes at the fastest rate
   the sink takes, as amdgpu trains an eDP panel, with enhanced framing where the sink has it and
   without downspread, as firmware trains the laptop's. The DP reference clock is the first DP
   DTO's modulo where firmware set it, and the deep sleep DTO's otherwise, which amdgpu sets to the
   same.
2. Works out the panel's schedule alone, linear and tiled, as for a connector's display
   ([Working out a schedule](#working-out-a-schedule)).
3. Stops the first pipe's `Presenter` and puts the monitor out as unplugging does, through the DIG
   firmware fed it from (`Pipe::putOutFirmware`), but with the pipe's hub and DPP left powered:
   their system aperture, which only firmware sets, is what every pipe copies.
4. Lights the panel on the first pipe as a connector's display is lit (`Pipe::lightPanel`), with
   the panel's parts in place of HDMI's: the DP DTO for the pixel clock, through the video BIOS's
   pixel clock table; the output formatted without dynamic expansion, which
   `opp1_set_dyn_expansion` does not give eDP; and the stream as waking starts it (steps 8 and 9 of
   [Waking the display](#waking-the-display)), the first front end on the first timing generator
   with the attributes `enc1_stream_encoder_dp_set_stream_attribute` writes for the mode
   (`dpStreamAttributes` in [modeset.h](modeset.h)). The surface is firmware's scanout, which the
   panel's must fit in.
5. Starts the `Presenter` there with both layouts' deadlines, starts the backlight's PWM with the
   period `dce_panel_cntl_hw_init` gives it where firmware left it off, switches the backlight on,
   and describes output 0 as the panel again, with its EDID. The monitor's connector then offers
   its own output, which the compositor lights on pipe 1, and the compositor asks the first output
   for its brightness again, since it shows another display.

Nothing changes if the panel does not answer, its EDID gives no mode its link carries, the hub
cannot fetch the mode, or the surface does not fit: the panel is switched off again and the monitor
stays output 0. Once lit, the panel is suspended and woken as if firmware had lit it. On the
laptop on 2026-11-17, starting with the lid closed and the Dell U2515H on the HDMI port, the panel
lit in the Dell's place and the Dell on pipe 1.

## Working out a schedule

What the hub needs to fetch every lit display in time is amdgpu's display mode calculation for
DCN 1.0, vendored unchanged in [dml](dml/README.md) and driven by
[bandwidth.cpp](bandwidth.cpp) as `dcn_validate_bandwidth` drives it, without the display core
around it. `calculateBandwidth` takes each lit display's mode, whether it is sent as HDMI, and its
surface's layout, and gives:

- the lowest voltage level at which every display can be fetched, and at it the display and DPP
  clocks, the display controller's clock and deep sleep floor, and the data fabric's, raised to
  the level's as amdgpu raises it;
- the hub's five watermarks, the same in all four sets as amdgpu gives them;
- for each display's pipe, its request sizes, delivery deadlines and time-to-urgent settings as
  the registers `hubp1_setup` and `hubp1_setup_interdependent` write, and the timing generator's
  global sync (vertical startup, update and ready) and second vertical interrupt.

The bounding box is amdgpu's (`dcn10_soc_defaults`, `dcn10_ip_defaults` and `dcn1_0_ip`), with the
SMU's clock table's fabric and display controller levels in place of its defaults, as amdgpu's
power play hands them over, and the memory's channels from the video BIOS's integrated system
information (`VideoBios::memoryChannels`); the laptop's says one, and amdgpu's watermarks match only
with one. Every surface is taken to be 32-bit and unscaled.

Two things differ from amdgpu. A display alone is never split across two pipes: where the lowest
level that can fetch the displays needs one split, or a DPP clock below the display clock, the
next level is tried, and where none serves, the mode is refused. And where the chroma plane a
surface lacks has no PTE groups, the two deadlines that divide by their count are written as 0,
which is what that division converts to on x86, where amdgpu and this driver run, so the build
machine computes the same.

`PipeLighting` works the schedule out for the panel's mode, read back from the first timing
generator (`timingOf` in [modeset.h](modeset.h)), beside the display being lit, three times: with
both surfaces linear, both tiled (`64K_S_X`), and both compressed, with the metadata pitch each
display's width gives. Like amdgpu's, the calculation takes every 32-bit surface to be one that may
carry DCC, so the compressed deadlines differ from the tiled ones only where the metadata's size
enters. The hub gets the clocks and watermarks that cover all three (`covering`), since either
pipe's `Presenter` may flip to any layout; pipe 1 is lit with the linear deadlines, and its
`Presenter` writes another layout's under the update lock with any flip that changes to it
(`Presenter::setDeadlines`), as amdgpu's full update writes them with the surface (`planPipe` in
[pipe.cpp](pipe.cpp)). The panel's pipe keeps the deadlines it was lit with: firmware's, or after
starting with the lid closed, the panel's alone, for each layout.

The `AMD GPU display bandwidth` host test ([bandwidth_test.cpp](bandwidth_test.cpp)) checks the
results against the two captures with both displays lit (The HDMI port): with the console's linear
surfaces, every hub register amdgpu wrote for the monitor, its global sync, the clocks and the
watermarks; under Hyprland, with compressed surfaces, each pipe's request,
deadline and TTU settings from the DTN log, the clocks and the watermarks. It also checks that the
panel beside a 3840x2160 display at 30 and at 60 Hz is supported, the second at voltage level 1.

## Suspend and resume

The driver suspends and resumes with the machine as
[drivers/README.md](../README.md#suspend-and-resume) describes. Suspending to RAM takes
the GPU's power, and firmware does not run its graphics driver again on the way back,
so waking leaves the engines without firmware and the display engine with none of its
settings: the panel dark, its link down and its power off. Resuming does what binding
did for the engines, and lights the panel from nothing, as binding does only after
[starting with the lid closed](#starting-with-the-lid-closed).

### The video BIOS

An APU has no option ROM; the system firmware hands its video BIOS to the operating
system in ACPI's `VFCT` table, which the driver reads through
[`Acpi.table`](../../services/acpi/acpi.capnp) ([vbios.cpp](vbios.cpp)). The image is
AtomBIOS: data tables describing the board, and command tables, byte code the vendor
wrote to do what a driver cannot know how to on a given board, such as sequence the
panel's power, start a PHY at a link rate, or set a pixel clock. amdgpu's display core
calls these tables for exactly those steps, so this driver does too, through an
interpreter ([atom.cpp](atom.cpp)) that is amdgpu's `atom.c` opcode for opcode, with
its bounds turned into failures and a table that spins on one jump for 2 s stopped
(amdgpu allows 20 s). Like amdgpu, it reads zero through an indirect I/O port the image
does not define and drops writes through one, and logs that.

From the display object table the driver finds the eDP connector's path: the encoder
whose transmitter drives it, and the hot plug detect pin and DDC line its records name,
looked up in the GPIO pin table as amdgpu's display core resolves them.

### Attaching the panel

Before its first SMU query the driver learns what it will need to light the panel
again ([panel.cpp](panel.cpp)):

- the path above, and that the video BIOS has the versions of the transmitter control
  (1.6), pixel clock (1.7) and display power gating (2.1) tables whose parameters it
  fills;
- that firmware left the path's DIG enabled with one front end, which takes the first
  timing generator, whose pixel clock is a DP DTO, and the pixel clock itself, the DTO's
  phase, with the mode the timing generator holds (`timingOf` in [modeset.h](modeset.h));
- over the panel's AUX channel ([aux.cpp](aux.cpp), amdgpu's `dce_aux.c` on DCN 1.0), the
  sink's capabilities, its eDP revision, and the link firmware trained: its rate, lanes,
  enhanced framing, downspread and eDP configuration.

Where firmware left the path's DIG off, the panel is dark and the rest waits for the driver to
light it ([Starting with the lid closed](#starting-with-the-lid-closed)).

Then, over I2C on the same AUX channel, it reads the panel's EDID at address 0x50, its base block
and first extension, as Linux's `drm_dp_i2c_xfer` does: each message opened by a bare address
with the transaction kept open, the offset written, the bytes read 16 at a time, and the
transaction closed by a bare address without it (`AuxChannel::readI2c`). Output 0 is described with
it, so the panel has a name, an identity and a size, from which the compositor gives it a scale as
it does a monitor. An EDID that cannot be read leaves the panel described without one, as the
built-in display.

If any of the rest is missing or unlike what the sequences below assume, the driver logs
why and refuses `DeviceProvider.suspend`, so the machine does not sleep.

### Suspending

Bring-up must have finished first; a suspend waits for it. Then the driver:

1. Holds clients: a context made or closed, a submission or a buffer freed waits until
   resume, and the kernel rings take nothing more. What they already have is given up to
   2 s to complete. The video engine is then stopped and powered down if it was up.
2. Puts every lit connector's display out, as unplugging it does, keeping its output's mode
   for waking to light it again ([Lighting a connector](#lighting-a-connector)), then blanks
   the first pipe as `Output.blank` does and holds it: a flip meanwhile is taken as while
   blanked, and blanking waits. The backlight's PWM goes to zero.
3. Records the pipe's configuration (below), then switches the panel off as amdgpu's
   display core drops a stream on eDP: the backlight enable off, the stream stopped at the
   next vertical blank, the sink waited on to go idle and put in D3, the PHY stopped and
   its encoder reset, the stream's front end disconnected, the panel's power off, and the
   timing generator stopped.
4. Keeps the graphics engine on (GFXOFF disallowed), turns clock gating off as amdgpu's
   first suspend phase ungates it, the graphics engine's and then the hubs', HDP's and the
   PCIe interface's, halts the CP and the MECs, stops the RLC and the IH, and takes the PSP's
   ring back. SDMA has been powered down since bring-up.

### Waking the display

Lighting the panel follows what amdgpu does on resume (`dcn10_init_hw`, then the commit
of the cached state), in this order:

1. The video BIOS's `asic_init` if waking has not already run it (see Waking the
   engines), and leaving VGA mode if the display is in it.
2. The display engine's golden settings: `EnableDispPowerGating` with `ATOM_INIT`, then
   each of the four pipes disabled.
3. The display clocks: the SMU told one display is up, with the lowest data fabric and
   display controller clocks and deep sleep clock amdgpu asked for on the laptop, then the
   display clock through the SMU's second mailbox, as `rv1_update_clocks` sets it, sized
   for the pixel clock as amdgpu's display mode library sizes it for one unscaled pipe
   (0.5% spread and 1% margin: 141 MHz for 138.65 MHz). The DP reference clock is set too
   if its divider changed.
4. The link encoder: the PHY's `INIT`, the AUX channel's and DIG's hot plug pin, and the
   recorded AUX PHY and hot plug detect settings.
5. Power gating handed back to the hardware, and the first pipe's DPP and DCHUBP powered
   on.
6. The recorded hub settings: its view of the frame buffer, watermarks and arbitration,
   and the first pipe's system aperture. That ends `Panel::restoreEngine`.
7. The panel lit on the first pipe in the mode it was lit in, as after
   [starting with the lid closed](#starting-with-the-lid-closed) (`Pipe::lightPanel`), with
   the clocks, watermarks and schedule the calculation gives it alone: the timing
   generator's clocks on, the pixel clock set by `SetPixelClock` on the DP DTO, the timing
   and output formatting worked out from the mode, and the generator started showing black.
8. The stream (`Panel::startStream`): its front end on the timing generator with the
   attributes worked out from the mode, then the panel's power on and hot plug detect
   awaited (300 ms), and the link trained. The transmitter table's `ENABLE` rewrites
   `DIG_BE_CNTL`, so the DIG is connected to its front end and hot plug pin after training,
   as `dce110_enable_stream` connects it after enabling the link.
9. The stream unblanked as `enc1_stream_encoder_dp_unblank` does: the M/N ratio seeded and
   measured, the FIFO resynchronized, video on from the next frame.
10. Under the timing generator's update lock, the pipe's power, fetch, deadlines, format,
    bypassed scaler and color, its blending and the surface, with the pipe left blanked.

The Presenter then takes the linear layout the pipe was lit in as its own, programs the
surface it shows in it, or in the tiled or compressed layout made from it with that layout's
deadlines,
enables the flip interrupt and unblanks, unless the pipe was blanked before the suspend;
the backlight enable comes on once the sink says it is ready (eDP 1.2's `SINK_STATUS`),
and the PWM is written back at its level.

The panel's link is trained as a DisplayPort display's is ([Training a
link](#training-a-link)), at the rate, lanes, framing and downspread firmware trained, or
`Panel::wake` chose, with no fallback to a slower link.

eDP's alternate scrambler reset has to be on at both ends or neither: a mismatch shows
as moving colored noise. Firmware turns it on at both at boot, and the source's half
(`DP_DPHY_INTERNAL_CTRL`) does not survive losing power. amdgpu turns it on for DCN 1.0
through the PSP's display topology application, which this driver does not load, and
the video BIOS's transmitter table does not set it. So the driver writes the source's
half as DCE's `setup_panel_mode` does, reads it back, and sets the panel's
`EDP_CONFIGURATION_SET` to match what it reads.

What is written back is only what nothing works out, which firmware sets and amdgpu's fast boot
leaves: the display clocks' gating and dividers, the AUX PHY and hot plug detect settings, the
hub's view of the frame buffer and its arbitration, and the system aperture, recorded before
the panel goes off in the order amdgpu's display core first writes each register in the
laptop's trace ([dcn.h](dcn.h)). Of those, the display controller's clock gating
(`DCFCLK_CNTL`'s gate disable), which firmware leaves off, is then turned on as amdgpu's
`dcn10_init_hw` turns it on, and at bind too (`Panel::gateClocks`), unless `displaycg=0` on the
boot line leaves it as firmware did. The pipe itself, its timing,
stream and plane, is worked out
from the panel's mode each time, as a connector's is; the mode is firmware's, read from the
first timing generator when the panel is attached, or its EDID's after starting with the lid
closed.

### Waking the engines

First, as `amdgpu_device_resume` posts the chip before any engine, the video BIOS's
`asic_init` if its scratch register says the chip was not initialized since power came
on: until it runs, the memory controller's view of the frame buffer is at its reset value
(GPU address 0) and the PSP refuses its ring. Then, before the display: the PSP's ring,
trusted region and the firmware images, as at
bind, then `PowerDownSdma` again, since whether the SMU keeps SDMA powered down through a suspend
is not known; the MMHUB's VMID 0, which the display engine reaches memory through, whatever the
PSP did, and every client's VMID on it with its own tables; the SMU's
[clock limits](#clock-limits); the function's MSI-X vector, which waking clears, and the IH's ring. After it: the
graphics engines as at bind, with their ring test, their interrupts, and the three
end-of-pipe fences bind checks them with; every client's
VMID on the GFXHUB with its own tables, which survive in memory; the compute queue; and,
as at bind, the clock gating outside the engines, then the graphics ring's doorbell, clock
gating and GFXOFF. GFXOFF needs
`RLC_PG_CNTL`'s `GFX_POWER_GATING_ENABLE`, which the SMU sets on `SetGfxCGPG`; at bind
firmware has left the RLC running when that message goes, but after a suspend to RAM it
goes while the RLC is stopped, and the bit stays clear, even when the message is sent again
once the RLC runs. So before GFXOFF is allowed again the bit is set in RLC safe mode as
`gfx_v9_0_enable_gfx_cg_power_gating` sets it; on the laptop the engine then powered off
200 ms after waking. Each ring starts empty,
with its fence at the last value it handed out: fence numbers carry on, and a client's
first submission waits for the previous fence before flushing its VMID. A submission
still pending, which only a ring that did not drain leaves, never completes, and its
context is lost. Then the held clients go on. Only what bring-up reached is
started again, and a part that fails is logged and the rest still run.

### Blanking the panel

Once `Output.blank` has the panel black and its backlight's PWM at zero, the driver
switches the panel off as amdgpu's display core drops an eDP stream when the screen is put
out (`switchPanel` in [amdgpu.cpp](amdgpu.cpp)): the first pipe's `Presenter` held as for a
suspend, so flips and the cursor wait, then `Panel::switchOff`, which is the second half of
step 3 of [Suspending](#suspending): the backlight enable off, the stream stopped at the next
vertical blank, the sink waited on to go idle and put in D3, the PHY stopped and its encoder
reset, the stream's front end disconnected, the panel's power off and the timing generator
stopped. The SMU is then told how many displays are still lit, none unless a connector's
display is, as `rv1_update_clocks` tells it when the last stream goes.

Unblanking lights it again before the picture comes back, as waking lights it from step 7 of
[Waking the display](#waking-the-display), with nothing before it but the link encoder's
initialization (step 4's), since the rest of the engine is as it was: the schedule worked out
for the panel beside the display pipe 1 shows, if it shows one, so the clocks and watermarks
cover both; the panel's power on after eDP's minimum off time, its hot plug detect awaited and
its link trained; the `Presenter` let go, still blanked; and the backlight enable on once the
sink says it is ready. `Output.blank` then unblanks and lights the backlight's PWM.

A suspend while the panel is off records what it records and leaves the panel off, and waking
or a reset lights it as always; a switch waits for either to finish, and neither happens
while the first pipe shows a monitor in place of a dark panel. `Switched the panel off` and
`Lit the panel again in N ms` are logged. `paneloff=0` on the boot line leaves the panel
powered behind the black.

### Checking without sleeping

`amdgpucycle=1` on the boot command line has the driver, two seconds after bring-up
settles, suspend and resume the device alone, a second apart, with the power on
throughout: the panel goes dark and comes back. It checks the power-down and power-up
sequences on the laptop without a suspend, though not what losing power does to the
engines. Without the power going, the PSP may refuse a second `SETUP_TMR`; that is then
logged and the firmware loaded into the region it has.

It is a poor stand-in for a suspend. Registers that only lose their value with the power,
such as the source's alternate scrambler reset, keep firmware's values through it, so it
passes where a suspend fails. The reverse also happens: with
power kept, the engines restart over state that a suspend clears, and on the laptop the
first client submission afterwards never completed, or the ring test failed, unless
`gfxoff=0`. A reset showed the same after its restart (see
[Resetting the GPU](#resetting-the-gpu)), so after this check too clock gating, power gating
and GFXOFF stay off until the next suspend to RAM.

### What has been checked

The interpreter's tests ([atom_test.cpp](atom_test.cpp)) run on the build machine
against images the test builds. Off the build machine, the laptop's own image (from the
2026-09-27 Linux captures) was run through this interpreter against a register file
replayed from the Linux trace: `EnableDispPowerGating(ATOM_INIT)` wrote the same 126
registers with the same values in the same order as amdgpu's call at trace lines
1291-1480; the eDP transmitter's `INIT` touched nothing, as in the trace;
`SetPixelClock` on the DP DTO wrote the pixel clock to `DP_DTO0_PHASE` and enabled the
DTO; `SetDCEClock` asks the SMU's second mailbox for the display clock, as amdgpu does;
and the transmitter's `ENABLE`, `DISABLE`, `POWER_ON`, `POWER_OFF`, backlight and
`SETUP_VSEMPH` actions ran without a fault, the PLL waits aside. On the laptop itself, a
suspend to RAM exercises the interpreter, the AUX channel and link training together;
see [Limitations](#limitations).

## Resetting the GPU

A ring that holds clients' work and has finished none of it for 2 s, amdgpu's timeout for
every ring, has hung: its command processor is waiting for something that will not come, has
stopped on a fault it does not retry (see [Reference data](#reference-data)), or is running a
shader that does not end, or the video engine has stopped. So has a ring whose CP rejected a
packet, which stops on it.

A hung graphics ring or compute queue first has the waves of its oldest submission's VMID
killed, as `amdgpu_ring_soft_recovery` does on GFX 9: an `SQ_CMD` kill broadcast to every SIMD
for waves of that VMID, in RLC safe mode, repeated for up to 10 ms until the ring retires
something. If it does, a shader that never ended was the hang: its context is lost, since its
work did not finish, and nothing else is disturbed. A compute queue that had waves killed is
then started again from empty before its next submission, once nothing is pending on it: on the
laptop the next submission after a kill was sometimes read to its end with no end-of-pipe event
outstanding, yet its fence was never written nor its interrupt raised. Otherwise, and at once for a rejected packet
or a video engine ring, the whole GPU is reset, as `amdgpu_device_gpu_recover` does: for MP1 10.0
`soc15_asic_reset_method` chooses a mode 2 reset, the SMU's `DeviceDriverReset` (`0x1e`) with
argument 2, which `soc15_asic_reset` makes on Picasso and not on the original Raven, whose reset
amdgpu calls incomplete, or Raven2. The driver resets only a Picasso too.

The reset is a suspend and a wake with the SMU's reset between them, since a suspend to RAM
already takes the GPU from nothing to serving ([Suspend and resume](#suspend-and-resume)), and
amdgpu likewise suspends every block, resets, and resumes them:

1. Clients are held as for a suspend, but the rings are not drained.
2. What a suspend stops is stopped: the video engine, the pipe blanked and the panel switched
   off, then the graphics engines, the clock gating outside the engines, the IH and the PSP's
   ring. Before the RLC stops, graphics
   power gating is turned off (`RLC_PG_CNTL`'s `GFX_POWER_GATING_ENABLE` and
   `GFX_PIPELINE_PG_ENABLE`), as amdgpu's suspend ungates it. Before the CP halts, each compute
   queue is dequeued, as `gfx_v9_0_kiq_fini_register` does, made inactive by hand if its MEC does
   not dequeue it within 100 ms, and has its registers put back as they were before the driver
   first started it.
3. Both memory hubs are turned off, as `gmc_v9_0_hw_fini` turns them off, the graphics engines
   are reset through `GRBM_SOFT_RESET` (the CP, its fetcher and graphics and compute halves, the
   RLC and the graphics pipeline, held for 50 us), as `gfx_v9_0_soft_reset` does, the compute
   queues' registers are put back again, the hubs' recorded faults are cleared, and the SMU is
   sent `DeviceDriverReset` with mode 2. The frame buffer's location, the graphics engine's
   status and control registers, the first MEC's instruction pointer and its translation cache's
   fault, the PSP's and SMU's message registers, the hubs' faults, and each compute queue,
   with the registers that differ from their values before its first start, are logged before
   the resets and after each.
4. What the rings had not finished is dropped, then everything waking starts is started again,
   with two differences: the video BIOS's `asic_init` runs whatever its scratch register says, as
   `amdgpu_device_reinit_after_reset` posts the chip after every reset; and the graphics engine's
   clock gating, power gating and GFXOFF stay off, as with `gfxoff=0`, until the next suspend to
   RAM, after which they are turned on again. The clock gating outside the engines is turned on
   again at once. With the power kept they left the graphics engine off and
   unreachable (below), so a reset costs the idle power GFXOFF saves until then. The graphics
   ring starts on its doorbell if that had been rung, as it is once power saving is on:
   `CP_RB_DOORBELL_CONTROL`'s `DOORBELL_HIT` survives the reset, and a ring started on its write
   pointer register then never ran (below). Otherwise it stays on the register, as with
   `gfxoff=0`.

A context with work on any ring when it hangs is lost, since the reset drops that work: its
progress page and `async_error` say so, as for a fault, and its memory and VMID go once the
client closes it. Contexts with nothing in flight go on as before, their page tables and memory
untouched, since the carve-out is system memory the reset leaves alone. Linux's amdgpu, by
contrast, tells every context that existed before a reset that one happened
(`AMDGPU_CTX_QUERY2_FLAGS_RESET`).

The screen goes dark while the panel is off and comes back showing what it showed. The display
still works if the engines do not come back, as it does without a GPU. A compositor whose
context was lost composes on the CPU, and on the GPU again a few seconds later
([Backends](../../services/windows.md#backends)).

Each reset is blamed on the program whose work the hung ring was stuck on, its oldest
submission's, or, for a rejected packet, the oldest on that ring; the Device Manager names the
program with each connection. After the fourth reset within a minute blamed on one program, so a
client that hangs the GPU again each time does not keep the screen going dark, the driver stops
serving that program: its contexts are lost and it is refused new ones (`kAccessDenied`) until the
driver starts again. A virtual machine's programs are blamed one by one, and the virtual machine
after the sixth ([virtual machines](../gpu.md#virtual-machines)). The driver stops serving every client when a reset does not bring the engines
back (their checks fail as they would on waking), when it cannot reset (another chip, or a panel
it could not attach so cannot light again), and after the ninth reset within a minute, whoever
they were blamed on. Every context is then lost and none is made (`kNoCall`), so clients turn to
the CPU.

Clients are limited too ([client isolation](../gpu.md#client-isolation)): a program's session may
hold 16 contexts. One more is refused with `kNotReady`, as is a context of a program that may open
the display when no VMID is left for it to keep, and logged with the program's name, as each
context is.

`amdgpufault=1` checks the reset at bind: the check's queue faults and stops the first MEC, and
the driver resets the GPU and serves clients once the first compute queue, on the same pipe,
raises its three interrupts again (step 15). [gpuhang](../../apps/gpu/gpuhang.cpp) hangs a GPU
that is serving, as a client can: `wait` has the graphics ring wait for a value in memory that
never comes, which only a reset ends; `fault` has the compute queue write to an unmapped
address, which loses its context at once and stops the MEC until a reset; and `shader` has the
compute queue run a shader that branches to itself, which killing its waves should end. It
reports when its context was lost, whether a new context's work then runs on both rings, and
the driver's count of hangs.

The registers are the reason for each step. On the laptop on 2026-11-10 (production builds,
`amdgpufault=1`):

- With only the SMU's reset, the SMU answered `DeviceDriverReset` in 56 us, but the graphics
  engines were as before it: `GRBM_STATUS` `a0003028` and `GRBM_STATUS2` `10000008`, and the
  faulted queue still active with its pointers.
- `GRBM_SOFT_RESET` cleared the first MEC (instruction pointer 0, `CPC_UTCL1_STATUS` 0), but not
  the queues' registers: the end-of-pipe queue's pointers, the indirect buffer's state and the
  like, which amdgpu's register start never writes. The compute queue started again on them
  read its packets and then wrote its own MQD's page in VMID 1, the faulted queue's, and the MEC
  stopped again.
- With the queues' registers put back, the compute queue ran and the driver served clients
  again, 1.2 s after the fault. `RLC_PG_CNTL` had kept `GFX_POWER_GATING_ENABLE` from before the
  reset, so the RLC started with graphics power gating on, and once clock gating and GFXOFF were
  on every graphics register read `ffffffff`, while `PWR_MISC_CNTL_STATUS` said the engine
  was on, a field amdgpu's `pwr_10_0_gfxip_control_over_cgpg` writes itself. The compositor's
  first submissions never ran, and a write to `SQ_CMD` to kill their waves hung the machine.
- With power gating turned off before the RLC stopped, as amdgpu's suspend does, the RLC started
  with it off, and the same happened once clock gating, power gating and GFXOFF were on again.
  They stay off after a reset (step 4), nor does a reset touch an engine that answers no
  register: the driver stops serving instead.
- The compositor, whose device the driver lost with every context, then crashed in RADV
  closing its swapchain: Graphite submitted again to the lost device. The drawing library
  does not submit to a lost device.
- With power saving off after the reset, the driver served clients 1.2 s after the fault, the
  compositor composed on the GPU and the desktop came up (production build, kept log). Before
  the reset, the register comparison showed the clients' compute queue still holding the
  check's last indirect buffer, in VMID 1 (`CP_HQD_IB_BASE_ADDR` `1_00030400`, `CP_HQD_VMID`
  `100`), and its end-of-pipe queue's pointers moved on, and the faulted queue holding
  `CP_HQD_ERROR` `00080000`. After `GRBM_SOFT_RESET` and putting the registers back, four of the
  compute queue's registers still differed from bind: its doorbell control's hit bit, its PQ
  control, `CP_HQD_HQ_STATUS0` and its write pointer, which writing them did not change.
- `gpuhang shader` with the desktop on the GPU found the compute queue already lost to GFXOFF
  (above), so no wave ran and killing waves could not help, and the reset that followed did not
  start the engines again: the graphics ring's test never ran, the CP idle with its read pointer
  at 0, the way a gated CP misses a write pointer moved by register. Clock gating had been on,
  and turning it off had left `RLC_CGTT_MGCG_OVERRIDE` at `ffffffe7` (`ffffffff` at bind) and
  `RLC_CGCG_CGLS_CTRL_3D` at `0000003c` (`0001003c`). With the compute queue started again
  when found lost and clock gating's registers put back as they were, `gpuhang shader` run twice
  had both hangs ended by killing the waves, and the first follow-up submission ran. The
  second follow-up's was read to its end but its fence never landed, and the queue was then
  found inactive at its power-on values. The reset that followed took 729 ms and its ring checks
  passed. With GFXOFF then held off while the compute queue had work pending, the same happened
  to the first run's follow-up with the queue still active: the CP idle, its end-of-pipe queue
  empty and no event outstanding, no fence and no interrupt. Three more runs after that reset,
  with clock gating, power gating and GFXOFF off, had every follow-up run. With the compute
  queue started again from empty after a kill, five runs from a fresh boot, with power saving on,
  were each ended by killing the waves, every follow-up ran, and nothing was reset.
- `gpuhang wait` from a fresh boot, with power saving on, had the reset's graphics ring never
  run, twice: the CP idle with its read pointer at 0, `CP_RB0_WPTR` reading 0 though it had been
  written, and `CP_RB_DOORBELL_CONTROL` `80000458`, the doorbell off but its hit bit set from
  before the reset. Neither writing the register again, nor the CP's polling of the write
  pointer in memory, nor a second `GRBM_SOFT_RESET` made it run. Three resets after compute
  hangs, also with power saving on, had started the ring on its register and passed, so why
  the register works after some resets and not others is not known. With the ring started on
  its doorbell when its hit bit is set, `gpuhang wait` run twice reset in 739 and 724 ms, the
  compositor composed on the GPU again 3 s after the first, and `gpuhang shader` then ended by
  killing the waves.

The mode 2 reset's effect on the display engine is not known either: if it leaves it running,
switching the panel off is more than the reset needs.

## Color

Each output converts what it shows as `Output.setColor` asks ([display.capnp](../display.capnp);
why and with what, in [color management](../../services/color.md#the-display-engine)).
DCN 1.0's DPP gives each pipe, before its planes are blended, a degamma stage, a 3x4 gamut remap
matrix and a regamma stage (Linux's `dcn10_dpp_cm.c`). The driver uses the sRGB curve in the
degamma's and the regamma's ROM (`CM_DGAM_CONTROL` and `CM_RGAM_CONTROL` mode 1), the gamut remap's
own coefficients (`CM_GAMUT_REMAP_C11_C12` to `C33_C34`, mode 1), S2.13 in two's complement, two to
a register, and for any other curve, the stage's RAM. A table is each point's base and step to the
next for each channel in a 19-bit float (sign, six exponent bits, twelve fraction bits), written
through the stage's `LUT_INDEX` and `LUT_DATA`, and the RAM's settings registers: the start, slope
and end of each channel, then where each of its regions, a power of two each, starts and how many
points it has. It goes into whichever of the stage's two RAMs is not in use (`LUT_WRITE_EN_MASK`),
with the RAMs' memory let on (`CM_MEM_PWR_CTRL`), and the stage switches to it (mode 3 or 4).

| Curve | Stage | Points, as Linux lays them out |
|---|---|---|
| A table the caller gives | Regamma | 194: sixteen to each power of two from 2^-12 to 1 and two from 1 to 2, as `cm_helper_translate_curve_to_hw_format` gives an SDR output |
| PQ | Regamma | 202: eight to each power of two from 2^-25 to 1 and two from 1 to 2, as it gives PQ, but with one the brightest the display is sent rather than 80 cd/m² |
| sRGB's carried on past one | Degamma | 192: sixteen to each power of two from 2^-12 to 1, as `cm_helper_translate_curve_to_degamma_hw_format` gives any |

The degamma takes no table of the caller's. [colorblocks.h](colorblocks.h) turns a transform into
these values, and `AMD GPU color blocks` checks them by evaluating the tables as the stages would:
the first against sRGB's curve it was made from, and the other two with a matrix between them
against the light an HDR output's values stand for, within half a ten-bit step of PQ.

A transform is its output's rather than its pipe's: a connector's output keeps it while dark and
gives it to the pipe that lights it, and the panel's output gives it to the first pipe. The
Presenter writes a table into its RAM at once, since the RAMs are not double-buffered, and programs
the rest under the timing generator's update lock, so the three stages change at one vertical
update; and again whenever the pipe is lit or wakes, since `Pipe::showPlane` and waking leave each
stage bypassed and the RAM empty. A pipe firmware lit may have every block bypassed (`CM_CONTROL`'s
`CM_BYPASS_EN`), which a conversion turns off and the log says. The output matrix, which converts
to YCbCr for the [4:2:2 fallback](#verifying-and-lighting-a-link), follows the regamma and is not
touched. A transform given with a mode (`OutputSetting.transform`) is given to the output while it
is dark, so a pipe never shows a picture through another's. Each change is logged at debug, as `Pipe 1 converts what it shows: degamma 1, gamut remap
...` with the six coefficient registers, or `Pipe 1 converts nothing of what it shows.`; the
compositor logs the matrix it asks for at info.

The compositor assumes the hardware cursor passes through these stages, as Linux scaling it for an
FP16 plane (`dcn10_set_cursor_sdr_white_level`) suggests. The night light shows whether it does: a
white pointer then warms with the screen.

## HDR

A connector's display that takes HDR10 can be lit in it (`OutputMode.hdr`): what is sent is then
PQ-encoded RGB in BT.2020, which the caller's transform makes of the picture ([Color](#color)), and
the display is told so. Which displays and modes offer it, and what they are sent, is `routeFor`'s in
[display.cpp](display.cpp):

- The EDID's CTA-861 extension says the display takes PQ (its HDR static metadata block) and BT.2020
  RGB (its colorimetry block), and a DisplayPort sink says it reads colorimetry from a VSC packet
  (DPCD 2210h), as amdgpu asks of one before it sends BT.2020. The panel offers no HDR.
- Over HDMI, ten bits a component where the EDID says it takes 30-bit deep color and the character
  rate, 5/4 of the pixel clock, is within what the display and its adaptor take
  (`tmdsFormatFor`); otherwise eight, dithered, which is all HDMI 2.0 carries of 3840x2160 at 60 Hz
  in RGB. The UNIPHY's PLL then runs at the character rate, which scrambling goes by, with
  `PHYPLL*_PIXCLK_RESYNC_CNTL` taking the pixel clock from it, and `HDMI_CONTROL` packs the deeper
  pixels.
- Over DisplayPort, ten bits where the display takes them (`Sink::takes` in
  [sink.h](../displayport/sink.h): its EDID says so, or HDMI's rules above and the port's own depth
  behind an adaptor) and the link carries them, then RGB at eight, then YCbCr 4:2:2 at ten and at
  eight, with BT.2020's matrix (`streamFor`).

Over HDMI the AVI InfoFrame says BT.2020 RGB, in the full range where the display lets the source
choose one, and a second, the Dynamic Range and Mastering InfoFrame, goes out in generic packet 5.
Over DisplayPort the main stream attributes' MISC1 leaves the encoding to a VSC packet (generic packet
0), with the same metadata in another (generic packet 3), both sent from the DIG's packet memory,
powered for them (`Pipe::startDpPackets`). [modeset.h](modeset.h) and
[packets.h](../displayport/packets.h) build them. The metadata is the
display's own: its primaries where they are wide and otherwise Display P3's, and its brightest and
darkest from its EDID, 1000 cd/m² where it does not say (`display::color::hdrOf`), since the
compositor fits every picture to those. It does not change with what is shown. HDR10+, Dolby Vision
and HLG are not sent.

## Reference data

On 2026-09-27 Linux 7.2.5 was booted on a Ryzen 5 PRO 3500U (Picasso, device `15d8`,
PCI revision `d2`, HP EliteBook 745 G6, BIOS R74 01.33.00). The captures stay outside
the repository. Among them is a trace of every register access amdgpu made while
binding: 34,455 reads and writes, with no events dropped. To make it, the machine was
booted with `modprobe.blacklist=amdgpu`, and the driver was then bound with the
`amdgpu` trace events enabled, so it started from the state firmware left.

The same day this driver ran on that machine (commit `e2ed26c2`, test build,
`keeplog=1`) and read the registers below. Each matches the first value amdgpu read in
the trace, except `RLC_CNTL`, which amdgpu first read only after loading firmware
through the PSP; a dash marks a register it did not read before writing.

| Register | This driver | Linux trace | Meaning |
|---|---|---|---|
| `RCC_CONFIG_MEMSIZE` | `00000800` | same | 2048 MB carve-out |
| `RCC_DEV0_EPF0_STRAP0` | `312d15d8` | same | strap revision 1, so not Raven2 |
| `MC_VM_FB_LOCATION_BASE`/`TOP` | `f400`/`f47f` | same | GPU range `f400000000`-`f47fffffff` |
| `MC_VM_FB_OFFSET` | `00000060` | same | physical `60000000`-`dfffffff` |
| `GB_ADDR_CONFIG` | `24000011` | same | before amdgpu's golden value `24000042` |
| `GRBM_STATUS` | `00003028` | - | idle: command FIFO space, depth and color blocks clean |
| `GRBM_STATUS2` | `00000008` | - | idle |
| `CP_ME_CNTL` | `15000000` | same | graphics front end (ME, PFP, CE) halted |
| `CP_MEC_CNTL` | `50000000` | - | both compute micro engines halted |
| `RLC_CNTL` | `00000000` | `00000001` after PSP loading | RLC stopped |
| `MP0_SMN_C2PMSG_33` | `80000000` | same | read once, first, by amdgpu |
| `MP0_SMN_C2PMSG_81` | `0000007e` | - | nonzero; PSP 11 reads that as its secure OS running |
| `MP1_SMN_C2PMSG_90` | `00000001` | same | SMU mailbox idle, last response OK |

On that machine the carve-out is the gap in the firmware memory map between low RAM
and the PCI window. The processor reaches all of it at its physical address, so an
APU needs neither BAR 0 nor a contiguous DMA pool to reach its frame buffer. BAR 0 is
a 256 MB window, BAR 2 holds the doorbells (2 MB), and BAR 5 the registers
(512 KB). The function has three MSI-X vectors.

In the trace amdgpu sent the SMU 34 messages, every one answered OK. Its first
queries returned firmware `041e5d00` (4.30.93), driver interface 6, and a graphics
clock range of 200 to 1200 MHz; each answer came within about 150 polls of the
response register. This driver's queries (commit `094d2deb`) returned the same four
values on the same machine.

The firmware files' versions match those amdgpu reported in debugfs: ASD `210000ed`,
SDMA `a9`, CE `50`, PFP `c3`, ME `a7`, MEC and MEC2 `1d8`, and RLC `6f`. On the same
machine this driver (commit `65a5bfc7`) read the same versions from the installed
files, chose `picasso_rlc.bin` for PCI revision `d2`, and mapped the carve-out, whose
probe write read back.

On the same machine this driver (commit `d414924b`) had the PSP load all twelve
images, still without programming either memory hub. With commit `a78e9d33` it then
set up the MMHUB, started SDMA, and had it write a value and fill 64 KB of the
carve-out, every dword correct and both guards intact. With commit `8130d2b6` SDMA raised three
traps through the IH's ring and MSI-X: three interrupts, three entries, nothing from
any other source. From submitting each fence and trap to the pump taking the entry
took 53, 55 and 55 us (test build, `keeplog=1`, 2026-09-27); that span includes
SDMA's work, the IH, the kernel's delivery and the executor's wake-up.

In the trace amdgpu programmed both memory hubs and the interrupt ring before its
first PSP access. It then created the ring at GPU `f400fa1000` (4 KB, type 2), which
the PSP answered with `80020000`, and submitted twenty commands back to back, each a
64-byte frame advancing the write pointer by 16 dwords; one more followed much later.
Completion is a fence in memory, so no register polling appears. amdgpu placed the
trusted region at `f47fc00000`, the top 4 MB, and its allocator reported no part of
the carve-out reserved by firmware.

The trace records registers, not the commands in memory, but amdgpu's code accounts
for its twenty: `SETUP_TMR`, fifteen `LOAD_IP_FW` (this driver's thirteen and the display
microcontroller's two), ASD, and the trusted applications, one of which
fails with status `0x7` on every boot.

In the trace amdgpu started SDMA about 200 ms after its PSP traffic: `PowerUpSdma`,
the golden settings, then the queue. Its ring and writeback were in the GART
(`SDMA0_GFX_RB_BASE` `00002660`, GPU `266000`) rather than the carve-out, and it
enabled the queue's doorbell. The MMHUB's control registers as firmware left them
read `MC_VM_MX_L1_TLB_CNTL` `00002501`, `VM_L2_CNTL` `00080602` (L2 cache off) and
`VM_CONTEXT0_CNTL` `007ffe80` (context 0 off); amdgpu wrote `00003d59`, `00080603` and
`007ffe01`, the values this driver's field changes produce.

amdgpu set up the IH's ring 0 before its first PSP command: 256 KB at bus address
`1ff080000` in system memory (`IH_RB_CNTL` `103301a1` once enabled: `MC_SPACE` 1,
snooped, read pointer re-arm, write pointer writeback and overflow detection), with its
read pointer doorbell on, and `INTERRUPT_CNTL` left `00000000`.

amdgpu started the graphics engines before SDMA, the reverse of this driver. Its power
management had already sent the SMU `SetGfxCGPG(1)` (trace line 955). It found the RLC
running (`RLC_CNTL` 1) once the PSP had loaded it, with graphics power gating enabled
(`RLC_PG_CNTL` 1) and the RLC controlling it (`PWR_MISC_CNTL_STATUS` 5). Without that
message, this driver (commit `ed2890e5`) read 0 and 4 there, and after its RLC restart,
which set the PWR bit itself, the CP stopped 0x98 dwords into the clear state, with its
CE parsing packets and `GRBM_STATUS` reporting `RSMU_RQ_PENDING`. Sending the message
(commit `01d54171`) brought both registers to amdgpu's values but left the stall: the
PFP had parsed no packet, its instruction pointer stuck at `38` with a register read
pending (`CP_STALLED_STAT2` `PFP_RCIU_READ_PENDING`), while the MECs were halted with
every pipe in reset. amdgpu unhalts the MECs right after the graphics ring's first
commit (trace line 10601), before its ring test. Doing the same (commit `2d91df82`), the
ring test passed and the ring wrote three fences, each raising an end-of-pipe interrupt,
61, 61 and 59 us after submission (test build, `keeplog=1`, 2026-09-27); with SDMA's
three traps, six interrupts carried six entries, none from another source. It stopped the RLC, gave it a 904-dword
clear-state buffer at GPU `f4009fa000` and jump tables at `f4009c0000`, and restarted
it. It then set up its kernel interface queue on the second MEC before the graphics
ring, which it placed in the GART (`CP_RB0_BASE` `000024b0`, 8 KB, `CP_RB0_CNTL`
`0000080a`), and unhalted both. Its first graphics ring test, writing `SCRATCH_REG0`,
took about 60 polls.

amdgpu's kernel interface queue is on the second MEC's second pipe (`GRBM_GFX_CNTL`
`00000009`). It enabled the doorbell aperture first thing (`RCC_DOORBELL_APER_EN` 0 to
1), gave that queue doorbell 0 (`CP_HQD_PQ_DOORBELL_CONTROL` `40000000`) and the MECs
the doorbell range 0 to `450`, and activated it by programming its registers directly;
its compute rings were then mapped through it with packets, which the register trace
does not show. This driver instead programs an ordinary compute queue on the first MEC
directly, with no queue mapping it, and on that machine (commit `c6526a90`) the queue
ran from its first doorbell: before it, `RCC_DOORBELL_APER_EN` read 0 as firmware left
it; after, the queue was active with doorbell control `40000018` and PQ control
`c030890b`. Its three end-of-pipe interrupts arrived 159, 57 and 84 us after submission
(test build, `keeplog=1`, 2026-09-27), the first slower perhaps because the MEC first
fetched the MQD; nine interrupts carried nine entries, none from another source, and
write pointer polling was never needed.

amdgpu enabled VMIDs 1 to 15 on the GFXHUB with `VM_CONTEXT1_CNTL` `007ffe87`: depth
3 and retry faults on. Picasso's GC 9.1 is not among the versions `amdgpu_gmc_noretry_set`
defaults to no retry; when the default was introduced (commit `d5cc02d97ab1`), Raven was
excluded as having "issues with noretry". Firmware leaves `VM_L2_PROTECTION_FAULT_CNTL`
`3ffffffc`, every fault redirected to the default page and none fatal, which amdgpu writes
back unchanged. With retry off (`007ffe07`, commit `211162ad`), this driver's VMID 1 queue
wrote three fences through its page tables, taking 41, 38 and 37 us (test build,
`keeplog=1`, 2026-09-28). Its write to the unmapped page raised one no-retry fault from
the UTCL2 (client `1b`) naming VMID 1 and the right address, with fault status
`00140b5c`: a write by client 5, the CPC. The fence never reached the default page and
the queue stopped. Its read pointer rested past the faulting packet (`400`, write
pointer `500`), with `CP_CPC_STATUS` `a0000041` reporting MEC1 busy. With retry allowed
as amdgpu allows it (`007ffe87`, commit `e30c8413`), the same write raised the same single
fault, still marked no-retry, so the CPC does not ask the hub to retry. The queue stalled
the same way, and neither mapping a page there nor flushing VMID 1 brought it back. Nothing
in amdgpu recovers a compute queue in place: a queue that stops is reset, through the
kernel interface queue's `UNMAP_QUEUES` with `RESET_QUEUES` in `gfx_v9_0_reset_kcq`.
Its pipe reset through `CP_MEC_CNTL` is enabled only on GC 9.4.3 and later with newer MEC
firmware. Neither register path worked here (commit `0b3be17c`): after a `RESET_WAVES`
dequeue request and then a pipe reset, the HQD was still active. `CPC_UTCL1_STATUS` read
`00000f01`, a fault latched by the CPC's translation cache (`FAULT_DETECTED`, UTCL1 ID
`f`), which amdgpu only ever reads for a register dump. A kernel interface queue on the
second MEC (commit `df32cac9`) fetched the six-dword `UNMAP_QUEUES` and never finished it.
Meanwhile the first compute queue, on the faulted queue's pipe, stopped taking packets.
`CP_MEC1_INSTR_PNTR` read `42d` in every run, so the first MEC's firmware is stalled on
the faulting write, and neither the MEC nor anything asking it to act can recover. On
Raven, amdgpu's recovery then falls back to a mode2 reset
(`soc15_asic_reset_method` for MP1 10.0), the SMU's `DeviceDriverReset` (`0x1e`) with mode
2. The kernel interface queue's first fence, a `RELEASE_MEM`, was fetched but never
completed (commit `ae629bc6`); amdgpu fences that queue with `WRITE_DATA`, which worked.

With commit `709e6213`, the frame buffer heap started at 9 MB, the minimum firmware
keeps, so the scanout's viewport was smaller than that. The context took VMID 1 and four
pages of tables from the heap, and the queue's three fences through heap memory
arrived in 43, 38 and 38 us (test build, `keeplog=1`, 2026-09-28). Its fence to a
system page mapped MTYPE NC and snooped raised its interrupt with no fault, and the
queue went idle, but the driver's write-back mapping of the page did not read the
fence value. With commit `6842f812` the same happened with the processor's lines
flushed before and after, and the value was nowhere on the page. A page mapped MTYPE UC
and snooped, as amdgpu's GART maps its own memory, received its fence at offset 0. So
a `RELEASE_MEM` value written to NC system memory stays in the GPU's L2: the release's
own writeback of the L2 happens before it writes the value. amdgpu's fences are in UC
memory for this reason, and clients' NC memory reaches the processor at the writeback
of the fence that follows their work. With commit `4dc7504c`, both NC fences read back
once the queue had written a following fence to heap memory, and the UC fence read back
at its interrupt; each interrupt arrived 38 us after submission, and no fault was
latched.

With commit `0817a06a`, the graphics ring and the compute queue each ran an indirect
buffer in VMID 1 whose value landed, and the progress page reported both (55 and 98 us
from submission). After the target address was remapped to another page, the graphics
ring's next buffer, run after the ring's own VM flush, still wrote to the old page. That
flush requested the invalidation with one `WRITE_DATA` and awaited it with a separate
`WAIT_REG_MEM`, amdgpu's fallback for old firmware. On GFX 9 before 9.4.2 the GFXHUB's
acknowledgement read just after a request can still be the previous invalidation's,
which is why amdgpu's own register flush reads the request back before polling. The
laptop's CP firmware (ME `a7`, PFP `c3`, MEC `1d8`, each feature version 54) is new
enough for the single write-and-wait `WAIT_REG_MEM` amdgpu uses instead, but with it
(commit `273eec68`) the result was the same. With commit `af8f4c60` the target's entry
pointed at the new page and every engine acknowledged, yet the value went to the old
page after both a flush from the ring and the driver's own register flush. Each
invalidation engine invalidates only within an address range; firmware leaves engine
0's at zero on both hubs, and amdgpu sets every engine's to all pages
(`gfxhub_v1_0_program_invalidation`). With the ranges set (commit `d65cca93`), all six
rounds passed: each value landed in the page its address mapped to, the compute queue
skipped its flush in round 5, and each round completed 46-98 us after submission.

[amdgpu-linux-query.c](../../tools/amdgpu-linux-query.c) records, on Linux, the
answers the driver must give Mesa's native-context `QUERY_INFO`: every `AMDGPU_INFO`
query RADV can make, as the raw bytes virglrenderer would pass back, and the capset
virglrenderer builds for the device. Its comment says how to build and run it. The
TestSuite's [amdgpu test](../../apps/testsuite/amdgpu.cpp) logs the driver's answers in the
same format.

On 2026-09-28 it ran on the laptop under Linux 7.2.5 (amdgpu 3.64.0), with `RADV_DEBUG=info`
and vulkaninfo from Mesa 26.2.2 beside it. The captures stay outside the repository. Linux
reported family 142, external revision `42`, chip revision 1, one shader engine and array,
8 of 11 CUs active (`cu_bitmap` `17f`, the first four always on), render backends `3` of 2
per engine, 4 texture channel caches, `GB_ADDR_CONFIG` `24000042`, a 25 MHz counter,
graphics clocks of 200 to 1200 MHz, memory clocks of 400 to 1200 MHz, DDR4 on a 64-bit bus,
PCI Express 3 x16, and client addresses `10000`-`800000000000` and
`ffff800000000000`-`ffffffffffbf0000`. The firmware versions matched the files'. RADV named
it "AMD Radeon Vega 8 Graphics (RADV RAVEN)", GFX 9.1 with one graphics and four compute
queues, SDMA 4.1, and the three VCN engines.

The driver answers the same except where it differs on purpose or cannot yet find the value:

- One compute ring rather than four, and SDMA and the JPEG decoder reported with no rings,
  since only the graphics ring, one compute queue and the video engine's decode and encode
  rings run clients' work. The firmware versions of the display engines it does not load
  are reported absent, as amdgpu reports them for blocks it has not started, and so is the
  video engine if it did not pass its check. So are sensors and the VBIOS.
- `ids_flags` is `1` rather than `15`: no TMZ, since there is no secure memory, and no gang
  submission, since a submission names one ring.
- Memory is reported as the client may use it: VRAM is the frame buffer memory its context may
  take, whose usage is how much of that anyone holds, and GTT its own limit and usage (see
  [Each context's memory](../gpu.md#each-contexts-memory)). amdgpu reports the device's, the
  whole carve-out as VRAM's total, which Mesa would size its heaps by.
- The memory clocks, VRAM type and bus width are zero. amdgpu reads them from the SMU's
  clock table and the VBIOS; the driver reads the clock table only for its
  [clock limits](#clock-limits).
- The PCI Express link is the function's own capability; amdgpu takes the lesser of it and
  the upstream port's.
- Only `GB_ADDR_CONFIG` can be read through `READ_MMR_REG`, and the answer is the value
  read once the golden settings were written, as amdgpu answers from its own copy. Read
  live, a client starting while the engine was idle, likely with GFXOFF having it off, was
  told the wrong pipe interleave.
- `MAX_IBS` is the driver's own limit on indirect buffers per submission, 64, for the
  graphics and compute rings and zero for the rest. amdgpu derives a limit for each ring
  from its size (`c0` for graphics, `7d` for compute on this laptop).

On 2026-09-28 the TestSuite's amdgpu test ran on the laptop against a build of `2d923b86`
and passed. Its answers differed from the Linux capture only as listed above. Buffers were
created and mapped in VRAM and GTT, a graphics submission and a compute submission that
depends on it both landed with their user fences, and an indirect buffer outside every
mapping was refused and counted as an asynchronous error.

With `amdgpufault=1`, the same build's write to GPU `100100000` raised one no-retry fault
from IH client `1b` in VMID 1. The GFXHUB's fault status read `00140b5c` and
`CPC_UTCL1_STATUS` read `00000f01`, as in the runs above. The driver served no clients,
and the rest of the system booted to the shell.

Linux loads the graphics, compute and SDMA firmware through the PSP on this chip. One
PSP `LOAD_TA` fails with status `0x7` on every boot, and Linux continues. Loading with
`amdgpu.fw_load_type=0` (direct loading) oopsed before any firmware was loaded:
that path omits the PSP and powerplay blocks, and the display code dereferenced the
missing powerplay object. So it is unknown whether the hardware accepts direct
loading. The SMU's firmware (4.30.93) is part of the system firmware; the driver only
sends it messages.

### Power and firmware order

The trace shows that firmware leaves the graphics block powered, and Linux never sends
`PowerUpGfx`. GFXOFF, which powers the block down while idle, stays off until the driver
sends `AllowGfxOff` (`0x07`). amdgpu does so about 100 ms after its init has gone idle,
and sends `DisallowGfxOff` (`0x08`) around its own register accesses. This driver does
the same once it serves clients.
The one power message SDMA needs before it starts is `PowerUpSdma`, which amdgpu sends just
before starting it; `PowerDownSdma` (`0x0d`) powers it down again once it has stopped. Firmware
leaves every engine halted with no firmware loaded: amdgpu's PSP ring traffic starts before its
first SMU message, and it touches no SDMA register until the PSP has loaded firmware, which is
why the PSP comes first here too.

### The display engine

A page flip on DCN 1.0 is a handful of register writes to HUBP 0, with the timing
firmware set up left alone. In the trace amdgpu wrote:

| Register (DCE segment 2) | Written | Meaning |
| --- | --- | --- |
| `HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT` (0x592) | 1 | Flip interrupt enabled |
| `HUBPREQ0_DCSURF_SURFACE_PITCH` (0x57b) | 0x77f | Pitch in pixels, less one |
| `HUBP0_DCSURF_SURFACE_CONFIG` (0x559) | 8 | 32-bit ARGB |
| `HUBPREQ0_DCSURF_FLIP_CONTROL` (0x58e) | 0 | Flip at vertical sync |
| `HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH` (0x57e) | 0xf4 | Then the low word |
| `HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS` (0x57d) | 0x7f000000 | Latches the flip |

`FLIP_CONTROL` then reads bit 31, flip pending, until the next vertical sync. The flip
interrupt reaches the IH as client 4 (DCE), source 0x4F
(`DCN_1_0__SRCID__HUBP0_FLIP_INTERRUPT`). Once Hyprland ran, it cycled three 16 MB buffers
in the carve-out about every 16.7 ms, with only these writes each time. The display engine
reads GPU addresses in the frame buffer location (0xf400000000 up) through the MMHUB's
system aperture, so heap blobs need no GART mapping.

The linear pitch is unexplained. amdgpu writes 0x77f, the pitch less one, for its
1920-pixel buffers. Firmware left 0x780 for its scanout, whose rows the firmware handoff
reports as 1920 pixels (7680 bytes), and a build that read that as the pitch less one drew
every row a pixel to the right of the last. So linear buffers keep firmware's pitch
register, and tiled ones follow amdgpu.

Hyprland's buffers were GFX9's `64K_S_X` swizzle (`TILING_CONFIG` 0x99: mode 25, 2D) with
`ADDR_CONFIG` 0x1402, derived from `GB_ADDR_CONFIG` (4 pipes, one shader engine, 2 render
backends; pipe and bank XOR bits 2 and 0), with DCC through a second, display-shaped copy
of the metadata that RADV retiles each frame. amdgpu split the screen across HUBP 0 and
HUBP 3, each fetching a 960-pixel half, and changed a pipe's layout only inside the OTG
master update lock. Between linear and tiled, the request size changed only in
`SWATH_HEIGHT` (1 row to 8). On the first pipe this driver writes `DCHUBP_REQ_SIZE_CONFIG`
0x055d0303 for tiled surfaces where firmware left 0x055d0300, with firmware's delivery deadlines.
Over the suite's tiled presents on 2026-09-30 (commit `9810cdd3`), `HUBP_UNDERFLOW_STATUS` was never
set. Those deadlines were computed for a linear surface fetched a row at a time. A pipe the driver
lit itself is given the deadlines of each layout instead ([Working out a
schedule](#working-out-a-schedule)).

### Compressed surfaces

Under Hyprland, in the HDMI captures' DRM state and hotplug trace ([The HDMI
port](#the-hdmi-port)), both displays' framebuffers had the modifier `0x0200000440417901`:
`64K_S_X` with DCC in independent 64-byte blocks of at most 64 bytes, retiled for the display, for
the GPU's two render backends and four pipes, and without constant encoding, which Picasso lacks. Each was one buffer of three
planes: the pixels, the metadata the display reads (a pitch of 2048 pixels for the panel's 1920,
at `0x870000`, right after the 1152 tiled rows) and the metadata RADV draws with (also 2048, at
`0x880000`). Mesa reported `use_display_dcc_with_retile_blit = 1` on the laptop: with two render
backends, the display cannot read the metadata in the shape the GPU writes it, so RADV copies it
into the display's shape as an image moves to the present layout (`radv_retile_dcc`). The
display's metadata is aligned to neither pipes nor render backends, so addrlib makes its blocks
4 KB, each covering 512x512 pixels, and its pitch is the width in whole blocks. For each flip of
such a surface amdgpu wrote, under the timing generator's update lock:

| Register (DCE segment 2) | Written | Meaning |
| --- | --- | --- |
| `HUBPREQ0_DCSURF_SURFACE_CONTROL` (0x58d) | 0x606 | DCC on in independent 64-byte blocks, for the primary and secondary surfaces |
| `HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH` (0x586) | 0xf4 | Then the low word |
| `HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS` (0x585) | 0x73870000 | The surface's address and the metadata plane's offset |

and then the surface's address, high word first, as for any flip. A full update also wrote
`DCSURF_SURFACE_PITCH` 0x07ff077f, the metadata's pitch and the surface's, each less one. This
driver writes the same: [surfaces.h](surfaces.h) makes the modifier and the register values, and
its `AMD GPU scan-out layouts` host test checks them against the captures. As with tiled surfaces,
the request size fetches 8 rows at a time, and the first pipe, where firmware lit it, keeps
firmware's deadlines. The schedule's compressed deadlines are amdgpu's for these surfaces
([Working out a schedule](#working-out-a-schedule)). The suite's `amdgpu presentation` test shows
a compressed buffer whose metadata says every block is uncompressed, which the display then reads
as it is. On the laptop on 2026-11-17 (production build `1650a28ce986`), RADV made Graphite's
swapchain images in the compressed layout, they were presented at 60 Hz, and the screen looked
right; that run's log was not checked for underflows. Drawing into them cost about a tenth less
GPU time than into tiled images without DCC (see [the drawing
library](../../library/drawing/README.md#presenting)). `displaydcc=0` on the boot line offers only
the tiled layout and refuses a compressed present, so nothing the display scans out is
compressed.

### The hardware cursor

DCN 1.0 draws a cursor per pipe. `Presenter::setCursor` and `moveCursor` write its registers in
the sequence amdgpu used for its own 256x256 cursor (trace lines 34655-34696), a single
`CUR0_VUPDATE_LOCK_SET0` hold around each change so the registers latch together:

| Register | Value | Meaning |
| --- | --- | --- |
| `CURSOR0_CURSOR_SURFACE_ADDRESS_HIGH`/`LOW` | `f4`, `01c00000` | Image in the carve-out |
| `CURSOR0_CURSOR_SIZE` | `01000100` | 256x256 |
| `CURSOR0_CURSOR_CONTROL` | `01020200`, then bit 0 | 256-pixel pitch, premultiplied, 2 lines a chunk |
| `HUBPREQ0_CURSOR_SETTINS` | `300` | Chunk deadline adjustment |
| `CNVC_CUR0_CURSOR0_CONTROL` | `0003ff20`, then bit 0 | The pipe's cursor color mode |
| `CURSOR0_CURSOR_POSITION` | `03bb021a` | x=955, y=538 |
| `CURSOR0_CURSOR_HOT_SPOT` | 0 | Pixels cut off the top left |
| `CURSOR0_CURSOR_DST_OFFSET` | `14a` | The position in reference clocks: x × 48 MHz / 138.65 MHz |

The image is the one the compositor sends, in the top left corner of a clear 256x256 buffer, one
of two in the carve-out so the one the pipe reads is never the one being written. A change takes
effect at the next vertical update, so an image does not tear. `DCN_CUR0_TTU_CNTL0` and
`CNTL1` are written once, as amdgpu's mode set wrote them; firmware has no cursor to set them
for. [cursor.h](cursor.h) holds the values and the position arithmetic, and `AMD GPU hardware
cursor` checks them against the trace. A blanked pipe has its cursor off, and resuming from a
suspend writes all of it again. A display put out for good takes the cursor with it
(`Presenter::forgetCursor`), so a pipe lit again shows none until the compositor gives it one: the
compositor's request to hide it comes after the output is put out, which refuses it. Its registers
are unchanged by a flip or by a layout change.

### The video engine's start

In the trace, amdgpu started the video engine when its first ring test needed it, late in its
init: `PowerUpVcn` with an argument of 0, then 100 us later the start,
whose writes this driver's match. Its firmware window was at GPU `f47fd00000`, 1 MB into the PSP's
trusted region, `0x5a000` bytes; its stack and context were frame buffer memory at
`f400f00000`, and its rings in the GART. The VCPU reported idle about 10 ms after leaving reset,
at the first poll after the first 10 ms wait. The decode ring wrote `UVD_SCRATCH9` and each encode
ring's read pointer moved (to `0x10`, after an `END` and 63 NOPs) within 3 ms. The indirect
buffer tests ran about 25 ms later, each submission taking 32 dwords of the decode ring and 64 of
an encode ring. A second after the last, amdgpu stopped the engine and sent `PowerDownVcn`.

The VCN firmware Linux loaded reported version `0310f000` (encoder 1.15, decoder 3). This
driver loads `0310f009`, a later revision of the same encoder and decoder versions; see
[Firmware](../video.md#firmware).

### The backlight

The laptop's ACPI tables give the panel `_BCL`, `_BCM` and `_BQC`, but `_BCM` only
records the level and raises an ATIF notification on the GPU's ACPI device
(`Notify(GFX0, 0xD0)` with the brightness in `ABRI`), leaving the GPU driver to set
the backlight. So brightness is this driver's to set, through the display engine's
backlight PWM.

In the Linux trace, firmware left the PWM on with a period of 0xfa0 and 12 integer bits
(`BL_PWM_PERIOD_CNTL` 0x000c0fa0) and an active count of 0xfa00, the whole period
(`BL_PWM_CNTL` 0xc000fa00). amdgpu set the brightness through the display
microcontroller's firmware, which the PSP loads there and does not here. Without it,
amdgpu's `dce_panel_cntl_set_backlight` writes the count itself, and so does
[backlight.cpp](backlight.cpp):

- At bind it keeps firmware's period, reads firmware's count back as the starting level,
  and sets `VRI_BRIGHT_ENABLE` in `BIOS_SCRATCH_2`, as `dce_panel_cntl_hw_init` does.
  A PWM firmware left off, or with no period, means no backlight, and the brightness calls
  answer `kNoCall`.
- A level is a share of the period from amdgpu's default minimum, 12/255, at level 0,
  to the whole period at 65535, linear in between. amdgpu scales ATIF's brightness curve
  over the same range ("Using custom brightness curve" in the laptop's Linux log); this
  driver does not read ATIF, so equal steps in level are equal steps in duty cycle,
  which the eye sees as larger at the dim end.
- The count is written under the PWM's group lock, set to ignore the timing generator's
  update lock, and the driver waits up to 1 ms for the update to leave the lock. The
  trace read the pending bit set before amdgpu wrote anything, so a pending update that
  never clears is logged once rather than treated as a failure.
- Blanking switches the backlight off, with a count of zero, once the timing generator
  shows black, then switches the panel off ([Blanking the panel](#blanking-the-panel));
  unblanking lights the panel again and switches the backlight back on at its level once
  the picture is back. A level set while blanked is shown on unblanking.

This drives the laptop's panel. The brightness keys are the compositor's; see
[Brightness](../../services/windows.md#brightness).

### The panel and its video BIOS

From the same captures: Linux fetched the video BIOS from `VFCT` (`SWBRT48929.001`,
2019/08/23), 54272 bytes. Its command tables include transmitter control 1.6, DIG
encoder control 1.5, pixel clock 1.7, display power gating 2.1, DCE clock 2.1 and AUX
channel transaction 1.2, the versions amdgpu's display core takes on DCN 1.0. Its
display object table has five paths: the eDP connector on UNIPHY A, with hot plug
detect pin 1 and DDC line 1 (AUX channel 0); DisplayPort on UNIPHY B, C and D; and the
USB-C connector's records.

Over AUX the panel reported DPCD 1.1 and eDP 1.2, at most two lanes at HBR (2.7 Gbps),
no TPS3, `MAX_DOWNSPREAD` `41` (0.5% downspread, and training without the AUX
handshake), eDP configuration `0b` (alternate scrambler reset among it), and a training
interval of 0. Firmware had trained it to `LINK_BW_SET` `0a` and `LANE_COUNT_SET` `82`:
two lanes at HBR with enhanced framing. It refused writes of the source's OUI (`303h`)
and of the PSR configuration (`170h`). The first timing generator ran at 138.65 MHz
(`DP_DTO0_PHASE` `0843a190` over a DP reference of 598.875 MHz) for 2080 by 1111 total.

amdgpu kept that link: its display core took the eDP as firmware lit it (eDP fast boot),
so the trace has no panel power-up or link training to compare with. It did run
`dcn10_init_hw`, whose golden settings call is in the trace, and it told the SMU one
display (`SetDisplayCount` 1), a fabric clock of at least 400 MHz, a display controller
clock of at least 300 MHz and a deep sleep clock of 9 MHz, the lowest levels it listed,
then asked for a 141 MHz display clock through the second mailbox (message 4).

### The HDMI port

On 2026-11-16 Linux 7.2.5 was booted on the same laptop with a Dell U2515H on the HDMI port and
captured twice with [capture-display-linux.sh](../../tools/capture-display-linux.sh): from the
console, with the driver bound under tracing as before, and under Hyprland. Neither trace dropped
events. Firmware showed nothing on the monitor before Linux started. What the captures show:

- **The path.** The port is the display object table's second path, DisplayPort on UNIPHY B with
  DDC line 2 and hot plug pin 2, which Linux names `DP-1`. In front of it is a Parade PS8209: on
  DDC line 2 at I2C address 0x40 it answers as a type 2 DP++ adaptor (`DP-HDMI ADAPTOR`, adaptor ID
  `a0`, OUI `001cf8`, device `PS8209`) passing a TMDS clock of up to 600 MHz (`MAX_TMDS_CLOCK`
  `f0`). amdgpu read those 32 bytes, then the EDID's two blocks at 0x50, through the display
  engine's I2C engine (`DC_I2C_*` and `DC_I2C_DDC2_*`), not the AUX channel, and drove the port as
  HDMI (`SIGNAL_TYPE_HDMI_TYPE_A`).
- **Hot plug.** Pin 2 interrupts through the IH as client 4 (DCE), source 9
  (`DCN_1_0__SRCID__DC_HPD2_INT`), with 1 in the entry's first data word, which names the pin
  counting from 0. Each unplug and replug, at the console and under Hyprland, raised one.
- **The mode.** The EDID's preferred timing: 241.5 MHz, 2560x1440 of 2720x1481, horizontal sync
  2608-2640 and positive, vertical sync 1443-1448 and negative; the screen is 553x311 mm.
- **The pipes.** The monitor got the second of everything, with no pipe split: OTG 1, HUBP 1,
  DPP 1, MPCC 1 into OPP 1, and DIG 1 as its stream encoder, fed from OTG 1 (`DIG_FE_CNTL` source
  1) in HDMI mode (`DIG_BE_CNTL` `10030000`), on UNIPHY B. The panel stayed on pipe 0, DIG 0 and the
  DP DTO. UNIPHY B's PLL was set through its undocumented `DCIO_UNIPHY1_UNIPHY_MACRO_CNTL_RESERVED*`
  registers, presumably by the video BIOS's pixel clock table, from 242.2993 s in the console
  trace; the stream, DIG and PHY came on between 242.2996 and 242.3020 s.
- **Clocks and deadlines.** With both displays lit, the display and DPP clocks were 245.134 MHz,
  the pixel clock with 0.5% spread and 1% margin, and DCFCLK (300 MHz, 16.6 MHz in deep sleep) and
  the data fabric (400 MHz) stayed at their lowest levels. Every watermark was 2.813 us higher
  under Hyprland, whose surfaces were `64K_S_X` with DCC, than with the console's linear ones
  (urgent 9.750 against 6.937 us). The captures' DTN logs (`amdgpu_dm_dtn_log`) hold each pipe's
  request, delivery deadline and TTU settings for both layouts.
- **Audio.** amdgpu set up DIG 1's HDMI audio packets (clock regeneration for 32, 44.1 and 48 kHz)
  and Azalia endpoint 1 even for the console ([HDMI audio](#hdmi-audio)). The HDA codec showed the
  monitor on pin `0x5`, its ELD offering two-channel LPCM at 32, 44.1 and 48 kHz.
- Hyprland placed the monitor right of the panel with their top edges level.
- **The other paths.** The video BIOS (from the 2026-09-27 captures) names four: eDP on UNIPHY A
  with DDC and AUX line 1 and hot plug pin 1, and DisplayPort on UNIPHY B, C and D with lines and
  pins 2, 3 and 4. A fifth path holds the USB-C connector's lookup records, and the integrated
  system information table's external display list repeats paths 1 to 3, with an unidentified
  capability bit (`0100`) on 2 and 3.

## Limitations

- **A reset loses every context with work in flight.** A hang that killing waves does not end
  resets the whole GPU (see [Resetting the GPU](#resetting-the-gpu)), which drops the work of
  every context on every ring, not only the one at fault, and switches the panel off and on.
  Nothing resets a single queue, as amdgpu's `gfx_v9_0_reset_kgq` and `gfx_v9_0_reset_kcq` do,
  and nothing resubmits the work of contexts that did not cause the hang. RAS is left out.
- **Frame buffer memory goes to whoever asks first.** Buffers never move between heaps, as
  amdgpu's TTM moves them, so a client that takes the heap's share for others keeps it until it
  frees it, and later contexts get system memory instead. The carve-out is charged to no one.
  Each context may hold half the machine's memory, where Linux holds every client together to
  that, so several heavy clients can pin most of it before the out-of-memory killer, which counts
  their charges, ends one. See [Each context's memory](../gpu.md#each-contexts-memory).
- **The panel has one mode.** It is lit in firmware's mode, or after starting with the lid
  closed in its EDID's preferred one ([Starting with the lid closed](#starting-with-the-lid-closed)),
  and output 0 offers no other.
- **One more display, and the panel's deadlines left alone.** The panel keeps its
  timing on the first pipe (OTG 0 and HUBP 0), in firmware's mode or its EDID's, with the
  delivery deadlines and global sync it was lit with whatever else is lit, where amdgpu works them
  out again for the displays together. A connector's display lights on pipe 1 only, at a mode
  whose schedule works out ([Working out a schedule](#working-out-a-schedule)); pipes 2 and 3 are
  not lit. The hub's watermarks and clocks cover linear, tiled and
  compressed surfaces on every pipe at once rather than following what each shows, as amdgpu's
  do, and a panel firmware lit fetches tiled and compressed surfaces to firmware's deadlines for
  its linear one. No surface is scaled or split across two pipes as amdgpu splits a display
  alone. See
  [Multiple displays](../../services/displays.md#limitations).
- **Eight bits a component outside HDR.** A display that is not lit in [HDR](#hdr) is sent eight bits
  a component, dithered, even where it takes ten.
- **DisplayPort without sound, several streams or repeaters.** A DisplayPort display is lit as one
  stream in RGB, or YCbCr 4:2:2 where RGB does not fit, with no audio, no Multi-Stream Transport (a
  sink that takes it is put in single-stream mode), and no repeaters trained in non-transparent mode;
  DSC and DisplayPort 2's 128b/132b rates are not DCN 1.0's. The voltage level is the bandwidth calculation's, which
  assumes four lanes, so a link at HBR3 (810 MHz) can run at a level whose PHY clock is 800 MHz.
  See [Verifying and lighting a link](#verifying-and-lighting-a-link).
- **Suspend for one panel.** Waking lights a built-in eDP panel on the first pipe, in
  the mode it was lit in, at the link it trained, with no fallback to a slower link; a
  machine without one refuses to suspend. A connector's display lit before is lit again
  afterwards ([Lighting a connector](#lighting-a-connector)). On the laptop a suspend to RAM
  (production build, 2026-10-08) woke with the desktop shown and working, in about 200 ms of
  the driver's resume, with GFXOFF switching the engine off again; on 2026-11-17 waking lit the
  panel from its mode, and the monitor on the HDMI port again with it. `amdgpucycle=1` does not
  predict a suspend (see [Checking without sleeping](#checking-without-sleeping)). See
  [Suspend and resume](#suspend-and-resume).
- **Logs from hardware.** The laptop has no serial port, and a hung GPU can take the
  screen with it. The [kept log](../../services/output.md#kept-logs)
  survives on a boot with `keeplog=<path>`. Each step that can hang calls `logSync`
  first, so the lines saying what it was about to do are stored. A kept log on a USB
  stick records nothing after a suspend to RAM, since the stick comes back as a new
  device; `logview -w` piped to a small Python script that writes standard input to a TCP
  socket, with `nc -lk` listening on another machine, carries the log across one.
