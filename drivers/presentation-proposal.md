# Proposal: presentation on the AMD GPU

**Status: proposal, accepted 2026-09-29 with the recommendations below.**
- Phase 1 done: on the laptop with commit `698b5e7f` the AMD driver bound the display and
  passed the suite, but drew with the wrong pitch (see [below](#what-the-hardware-needs)),
  fixed in `d3eb59d5`.
- Phase 2 done: on the laptop with commit `d8e15c18`, the suite's check presented two
  blobs in turn, and its six flips completed 15.8 ms, then 16.6 ms apart, one a frame at
  60 Hz, each by its interrupt. `present` reports the timeline its completion is on, zero
  where the blob is already on the screen, so a flip that completes later fits the same
  interface.
- Phase 3 done: on the laptop on 2026-09-29, the suite's run of `vkpresent` presented 120
  frames through `VK_KHR_display` at 1920x1080 in 1989 ms, 16.6 to 16.7 ms apart after the
  first (median 16.6 ms), one a frame at 60 Hz. See the
  [Mesa port](../ports/mesa/README.md#presenting).
- Phase 4 done: `drawing::VulkanDisplay` presents Graphite surfaces drawn into swapchain
  images. On the laptop on 2026-09-29, `graphitepresent` presented 240 compositor-shaped
  1920x1080 frames one a frame at 60 Hz, recording each in a median of 84 us and drawing
  it on the GPU in a median of 4.96 ms at the 200 MHz graphics clock the SMU keeps for
  that load, where filling the linear image takes three times as long as a tiled one; see the
  [drawing library](../library/drawing/README.md#presenting).

Step 8 of the
[AMD GPU bring-up](amdgpu/README.md#proposed-bring-up). RADV draws on the laptop, and
Graphite draws through it, but the result only reaches the screen by being read back to
the CPU. This proposal gets GPU-drawn frames to the panel without a copy, and without
porting amdgpu's display core.

## Where things are

- [FirmwareFb](firmwarefb/README.md) owns the `display` class on the laptop. The
  compositor draws with Skia on the CPU into a RAM pageset, and `Display.flush` copies
  each damaged rectangle into the GOP framebuffer, which firmware's display engine scans
  out. The Device Manager binds FirmwareFb only after the native drivers have had the
  device, and once it has, no native `display` driver binds.
- [AmdGpu](amdgpu/README.md) is a `gpu` device serving [`Gpu`](gpu.capnp) in the
  amdgpu native-context protocol. Its `present` answers `kNoCall`. It reads the display
  engine's viewport only to keep firmware's scanout out of its heap.
- `Gpu.present` already exists. VirtioGpu ([gpu.md](gpu.md)) implements it as a direct blob
  scanout, and nothing calls it yet.
- The Mesa port builds no window-system integration (`-Dplatforms=[]`), and nothing
  presents a Graphite surface.

## What the hardware needs

The Linux capture from the laptop (`~/Downloads/gpu-data/trace`, 2026-09-27) shows that a
page flip on DCN 1.0 is a handful of register writes to HUBP 0, with the timing firmware
set up left alone:

| Register (DCE segment 2) | Written | Meaning |
| --- | --- | --- |
| `HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT` (0x592) | 1 | Flip interrupt enabled |
| `HUBPREQ0_DCSURF_SURFACE_PITCH` (0x57b) | 0x77f | Pitch in pixels; see below |
| `HUBP0_DCSURF_SURFACE_CONFIG` (0x559) | 8 | 32-bit ARGB |
| `HUBPREQ0_DCSURF_FLIP_CONTROL` (0x58e) | 0 | Flip at vertical sync |
| `HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH` (0x57e) | 0xf4 | Then the low word |
| `HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS` (0x57d) | 0x7f000000 | Latches the flip |

`FLIP_CONTROL` then reads bit 31, flip pending, until the next vertical sync. The flip
interrupt reaches the IH as client 4 (DCE), source 0x4F
(`DCN_1_0__SRCID__HUBP0_FLIP_INTERRUPT`). Once Hyprland ran, it cycled three 16 MB
buffers in the carve-out (GPU 0xf47a000000, 0xf47b000000 and 0xf47c000000) about every
16.7 ms, one flip per 60 Hz frame, with only these writes each time.

The pitch is not settled. amdgpu writes the pitch less one, 0x77f for its 1920-pixel
buffers. Firmware left 0x780 for its scanout, whose rows the firmware handoff reports as
1920 pixels (7680 bytes), and the phase 1 build that read it as the pitch less one drew
every row a pixel to the right of the last. Flipped buffers therefore get firmware's
pitch, and the driver leaves the register as firmware set it.

## Proposal

1. **AmdGpu becomes the laptop's display driver.** Its manifest class becomes
   `display`, and it serves [`Display`](display.capnp), with `Gpu` reached through
   `Display.accelerator`, as VirtioGpu's is. libgpu already falls back to the
   accelerator of `display/0`, so RADV finds the GPU unchanged. FirmwareFb remains the
   display wherever AmdGpu does not bind.
2. **The display comes up before the GPU does.** `Display` depends only on the display
   engine's registers, which firmware left running: the mode comes from the viewport and
   pitch, and the scanout from the surface address. It answers as soon as the driver has
   its registers, before the PSP, SMU and graphics steps, so a failure in any of those
   leaves a working screen. Only `accelerator` waits for them.
3. **No modesetting.** Firmware's timing, one pipe (OTG 0 and HUBP 0), one mode and one
   format (linear 32-bit XRGB). Mode changes, EDID, hotplug and backlight wait for a
   display driver proper.
4. **CPU drawing keeps working as it does.** `Display.frame` stays a RAM pageset, and
   `flush` copies the damage into the scanout firmware left, as FirmwareFb does today.
   The compositor does not change for this.
5. **`Gpu.present` flips.** A blob in the frame buffer heap, linear, the mode's size and
   format, with a pitch the display engine accepts, becomes the scanout at the next
   vertical sync. `present` answers once the flip is queued. Its completion token
   completes on the context's progress page when the flip interrupt says the old buffer
   is no longer being read, which is when the client may draw into it again. A later
   `Display.flush` flips back to the CPU surface. `blank` blanks HUBP 0.
6. **A Vulkan window-system backend.** `VK_KHR_display` in Mesa's WSI, over `Display`
   and `present`: one display, its one mode and one plane, as the laptop has. Each
   swapchain image is a scanout-capable blob, and `vkQueuePresentKHR` waits for the
   rendering and calls `present`. Graphite, and anything else using Vulkan, then presents
   through the standard API rather than a DesktopOS-specific export of Vulkan memory. See
   the [amendment](#amendment-phase-3) for why this platform, and how the WSI reaches the
   blob behind an image.
7. **The compositor on the GPU is a separate proposal.** Drawing the scene with
   Graphite needs window contents as textures, which is its own design. The first
   client of the steps above is a test program that owns the screen.

## Phases

Each phase is one or more laptop boots. QEMU emulates no AMD display engine, so
FirmwareFb keeps passing there and on the `--hardware` set, and UTM covers the Mesa side
of phase 3 only as far as Venus shares it.

1. **AmdGpu serves `Display`.** Class `display`, `Gpu` through `accelerator`, the
   mode from the registers, CPU flush into firmware's scanout, `blank` through
   `HUBP_BLANK_EN`, and the flip interrupt enabled and counted. The suite's display
   and compositor tests pass on the laptop with `display/0` bound to `driver.amdgpu`,
   and RADV still runs.
2. **Flips.** `present` for heap blobs, completion from the flip interrupt, and flush
   flipping back. A suite check draws two buffers of different colors through the native
   context, presents them in turn, and records the interval between completions and
   what `FLIP_CONTROL` and the surface address read, then flushes back.
3. **WSI.** In the order the [amendment](#amendment-phase-3) gives: handle descriptors;
   blob export and import in libgpu and both Mesa backends; `VK_KHR_display`; and a small
   Vulkan program that clears a swapchain image to a new color each frame and presents
   it, run by the suite and timed.
4. **Graphite presents.** `drawing::VulkanContext` draws into swapchain images; the
   proposal for the compositor follows from what this measures.

## Amendment: phase 3

**Accepted 2026-09-29 as proposed: `VK_KHR_display`, and handle descriptors.** Two things the accepted proposal assumed do not
hold.

**A private surface cannot pass the loader.** The Khronos loader creates surfaces itself
for the platforms it knows, and sends any other instance-level function to its
physical-device trampolines ([gpa_helper.c](../external/Vulkan-Loader/loader/gpa_helper.c)),
which would take the `VkInstance` for a physical device. Of the platforms it knows,
`VK_KHR_display` is the one that fits: a program takes a display, its mode and a plane,
with no window system, which is what owning the laptop's screen is. Mesa's implementation
of it drives Linux KMS, so the port replaces it, as it replaced the transports: displays
from `Display.mode`, one plane, and a swapchain presenting through `Gpu.present`.

**The WSI needs the blob behind an image.** Mesa's WSI allocates each swapchain image
through the driver and finds its memory by exporting it as a dma-buf file descriptor.
In the port, both drivers' exports already end in DesktopOS code: RADV's in `vdrm`'s
`bo_export_dmabuf` and Venus's in its renderer backend, both of which refuse today. The
proposal is a DesktopOS equivalent of a dma-buf:

1. **Handle descriptors.** A descriptor kind in the [C runtime's
   table](../library/base-cpp/files.cpp) that holds a kernel handle: `dup` duplicates it,
   `close` closes it, and two functions wrap a handle in a descriptor and read it back.
2. **Blob export and import.** libgpu wraps a duplicate of a resource's `GpuResource`
   channel in a handle descriptor, and opens a resource from one. The channel is the
   capability; nothing about a blob is global.
3. **Both Mesa backends export** through it, so RADV's and Venus's `vkGetMemoryFdKHR`
   answer for scanout memory.
4. **`VK_KHR_display`**, built on 1 to 3.
5. **The test program.**

The same descriptors are how clients' GPU buffers would later reach the compositor, so
this is not only for the WSI.

## Decisions

Made in review on 2026-09-29, each as recommended below: AmdGpu becomes the `display`
driver; CPU flushes go to firmware's scanout; Vulkan presents through a Mesa WSI
backend; and scanout accepts linear buffers only.

## Questions for review

1. **Ownership.** Recommended: AmdGpu's class becomes `display`, as above. The
   alternative keeps it a `gpu` and has it publish a display child for a second driver
   in the same process; that keeps `gpu/0` but adds a bus to a driver that has no
   other children.
2. **The CPU surface.** Recommended: keep flushing into firmware's scanout, which is
   already on the screen, so phase 1 flips nothing. The alternative allocates the
   driver's own surface from the heap and flips to it at start, which exercises the flip
   in phase 1 but makes the first screen depend on it.
3. **Tiling.** Recommended: linear only. DCN 1.0 also scans out GFX9's tiled layouts,
   which render faster, but the WSI would then have to agree layouts with RADV.
4. **Presenting without the WSI.** Recommended: the WSI. A DesktopOS entry point that
   hands back the blob behind a `VkDeviceMemory` would be quicker to write, but every
   Vulkan client would then need DesktopOS-specific code to present.

## Risks

- The flip interrupt may need routing that the trace does not show, since amdgpu's
  display core set it up during its own initialization. If it does not arrive, polling
  `FLIP_CONTROL` bit 31 on a timer still completes flips, less promptly.
- The surface address is a GPU address in the frame buffer location
  (0xf400000000 up). The display engine reads through the MMHUB's system aperture, which
  the driver already enables, so heap blobs should need no GART mapping, as the trace's
  buffers did not.
- A buffer must be finished before it is flipped to. `present` has to wait for the
  client's rendering to complete, or the screen shows it half-drawn; the WSI passes the
  rendering's completion as a dependency.
- Until a mode-2 GPU reset exists, a hung GPU leaves the last flipped buffer on the
  screen with no way to recover it short of a reboot. The CPU path keeps working only if
  the display engine is not what hung.
