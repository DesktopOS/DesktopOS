# Proposal: composition on the GPU

**Status: proposal, accepted 2026-09-30 with the recommendations below.**
- Phase 0: the compositor records its passes, and the suite's `measureComposition`
  reports them (see [Measuring composition](windows.md#measuring-composition)). The
  laptop's figures for a window's commits are under [The CPU baseline](#the-cpu-baseline).
  Its full-screen redraw and `ui-demo` workloads have run only under QEMU so far.

The compositor draws the screen with Skia on the CPU and flushes damaged rectangles to the
display ([windows.md](windows.md)). On the laptop the AMD driver can now show Vulkan
swapchain images drawn by Skia Graphite, in the GPU's tiled layout, one a frame at
60 Hz ([presentation proposal](../drivers/presentation-proposal.md)). This proposal has
the compositor draw with Graphite and present through that path where it can, and keep the
CPU path everywhere else. Client programs keep drawing on the CPU; GPU-drawn clients are a
later proposal.

## Where things are

- **Scene** ([scene.h](compositor/scene.h)) composites windows, chrome and the cursor
  through an `SkCanvas`. Only two things tie it to the CPU: `composite` wraps the
  framebuffer as a raster surface, and `draw` wraps each window's pixels as a raster image.
  Frames, captions, glyphs, icons and the cursor are ordinary Skia drawing. Glyphs are
  immutable `SkImage`s cached per codepoint ([text.cpp](../library/drawing/text.cpp)).
- **Window buffers** are pagesets the compositor mints in `Window.acquire` and hands to the
  client, which maps them and draws with raster Skia. `acquire` already returns the stride
  rather than assuming packed rows, and minting the memory was chosen partly so that the
  compositor could later allocate memory it can scan out or sample
  ([window.capnp](compositor/window.capnp)).
- **Presenting** is one pass at a time on the compositor's single executor
  (`Screen::present` in [compositor.cpp](compositor/compositor.cpp)): composite every
  damaged rectangle, send `Display.flush` for each, then answer the commits whose damage the
  pass took, which releases replaced buffers to their clients. On the laptop, `flush` copies
  into firmware's scanout, and flips back to it if a Vulkan program's image is showing.
- **The GPU side** on the laptop: `drawing::VulkanDisplay` owns a swapchain of two images,
  `present` returns once the image is on the screen, and the display's GPU is also a Vulkan
  device the compositor can use ([drawing library](../library/drawing/README.md#presenting)).
  `graphitepresent`'s compositor-shaped frame, with overlapping windows and shadows this
  compositor does not draw, takes the GPU 3.23 ms at the 200 MHz clock the SMU keeps for
  that load. The compositor's own startup probe of Venus blob mapping (`probeGpu`) is the
  only GPU code it has.
- **The CPU compositor on the laptop** is measured below.

## The CPU baseline

`measureComposition` in the x86_64 test build on the laptop (Ryzen with Vega 8, firmware's
1920x1080 scanout at a scale of 240/120, the kept log of 2026-09-30). The window was
948x1028, 47% of the screen. Medians of 60 frames each:

| Change | Pixels | Drawing | Presenting | Commit answered after |
| --- | ---: | ---: | ---: | ---: |
| The whole window | 974,544 | 1,081 us | 1,090 us | 2,242 us |
| A line of text | 37,920 | 74 us | 65 us | 198 us |
| A 32-pixel square | 1,024 | 44 us | 47 us | 146 us |

Drawing and presenting each cost about 1.1 ns a pixel for a whole window, so a full-screen
redraw should take about 2.3 ms to draw and 2.3 ms to present. That is extrapolated, not
measured. The one full-screen pass the run recorded was the window opening. It took
17.7 ms to draw and 4.7 ms to present, and most of that was not pixels. Its rectangles
also held 4,147,200 pixels, twice the screen: `Scene::damage` kept rectangles that a later,
larger one held. It now drops them. `ui-demo` animated at a mean of 4.8 ms of painting
and 0.5 ms of committing a frame, but its passes were not recorded.

Under QEMU (TCG, 2560x1920 at 240/120, two tiled windows, 2026-09-30), redrawing the whole
screen took a median of 93 ms (x86_64) and 110 ms (aarch64) to draw. Content from the two
window buffers was about 3 ms of that. Timing added temporarily and then removed put the
rest in two places. Filling the desktop background took about 32-39 ms. Each caption's
gradient took about 24 ms for 1268x40 pixels. TCG is known to inflate Skia's
floating-point pipelines, so these figures say where to look on the laptop, not what the
laptop will measure.

What this means for the backends:

- **Throughput is not the reason to move.** For a screen's worth of change the CPU path
  costs about the same as the 3.2 ms `graphitepresent` measured for its frame on the GPU at
  200 MHz. The CPU path's cost follows the damage, and small changes take tens of
  microseconds.
- **A synchronous flip is the largest cost.** On the CPU path a small commit is answered in
  under 0.2 ms. On the proposed GPU path it would wait for the flip, and `vkpresent`'s
  presents took about 16.5 ms. That would make a client typing one character wait up to a
  frame. [Question 2](#questions-for-review) needs answering before phase 3 ships, not
  after.
- **What the GPU does buy** is compositor CPU time for large damage, linear resampling
  (question 4), and frames that change only on the flip. None of these has been measured
  on the CPU side yet.

## Proposal

1. **Two backends behind one Scene.** The compositor opens `drawing::VulkanContext` and
   `VulkanDisplay` at startup. Where both open, it composites with Graphite into swapchain
   images and presents them; anywhere else (QEMU, UTM, FirmwareFb, a Vulkan failure) it
   keeps today's CPU path unchanged. `Scene::composite` takes the canvas to draw into, and
   the images to draw each window with come from the backend, so Scene's rules and host
   tests stay one implementation.

2. **Window buffers the GPU samples in place.** In the GPU backend, `acquire` creates a
   linear, host-visible, CPU-cached Vulkan image the buffer's size, exports its memory, and
   hands the client the memory's pageset, with the image's row pitch as the stride. The
   client maps and draws into it exactly as now, so the protocol, `library/window` and every
   client are unchanged. The compositor wraps the same image as a Graphite texture and
   samples it directly: nothing is copied or uploaded on a commit. The memory is snooped
   system memory, so a client's writes are visible to the GPU once its commit arrives, as
   they are to the CPU compositor now.

3. **Damage by buffer age.** A swapchain image holds what was drawn into it two frames ago,
   so each frame redraws its own damage and the previous frame's, clipped, and loads the
   rest. A frame whose pointer moved redraws two small rectangles, not the screen, which
   keeps the GPU's work proportional to what changed, as the CPU path's is.

4. **Presenting stays one pass at a time, and synchronous at first.** A pass acquires an
   image, draws, and presents; `present` returns once the frame is on the screen, and the
   pass then answers the commits it carried, exactly where it now answers them after the
   flushes. A buffer replaced in that frame is no longer sampled once its frame is on the
   screen, so the existing release rule holds without fences. The cost is that the
   executor is blocked until the flip, up to a frame, while anything animates; input and
   commits queue meanwhile. Phase 3 measures what that costs before choosing a fix; see
   [question 2](#questions-for-review).

5. **The CPU path is the fallback.** A Vulkan error while drawing or presenting
   (`VK_ERROR_DEVICE_LOST` above all) closes the GPU backend, damages the whole screen,
   and continues on the CPU path, whose first `Display.flush` flips the display back to
   firmware's surface. Blanking works the same on both, since `Display.blank` blanks the
   pipe whatever it shows.

6. **Not proposed here.** GPU-drawn clients (a client rendering with Graphite into its
   window buffer needs Vulkan import of shared memory in RADV and fences between
   processes), direct scanout of a full-screen client, the display engine's hardware cursor,
   and a render thread.

## Phases

0. **Measure the CPU compositor on the laptop.** Composition time per pass, pixels drawn and
   flush time, reported where the laptop's kept log can carry them, over a suite workload:
   a full-screen redraw, the Console typing, and `ui-demo` animating. This is the baseline
   the GPU backend must beat, and says which of its costs matter.
1. **Scene draws through backend images.** `composite(SkCanvas &)` and a per-window image
   supplied by the caller; the CPU backend supplies raster images of the pagesets as now.
   No change in behavior; host tests and both suites pass.
2. **Shared window images.** `drawing::VulkanContext` makes a linear host-visible image,
   exports its memory, and libgpu gives the pageset behind an imported resource, which
   `desktop_gpu_resource_map` already obtains and maps. A suite check on the laptop writes a
   pattern through the pageset, draws the image with Graphite and reads it back.
3. **The GPU backend.** Startup selection, shared buffers from `acquire`, buffer-age damage,
   presenting, and the fallback. On the laptop: the suite passes with the compositor on the
   GPU, and phase 0's measurements are repeated.

QEMU presents no Vulkan display, so phases 2 and 3 run only on the laptop. UTM's Venus
device draws with Graphite offscreen but cannot share memory (VirtioGpu refuses `share`),
so it can run Scene on a Graphite surface against the CPU drawing, as the
[Graphite test](../apps/testsuite/graphite.cpp) does, but not the shared buffers.

## Questions for review

1. **Window memory.** Recommended: shared images sampled in place (2 above). The
   alternative keeps pagesets and copies each commit's damage into GPU textures, which
   costs a copy per commit but lets the GPU sample tiled textures from its own memory.
   Linear textures in snooped system memory may sample more slowly; phase 2 can measure it,
   and the copy is a fallback if they do.
2. **Blocking on the flip.** Recommended: present synchronously first and measure how long
   the executor waits and how late input is handled while something animates. If it
   matters, the choice is between a non-blocking `present` in the WSI, as Vulkan's usual
   FIFO semantics are, with three images so acquiring rarely waits, and a render thread
   that plays back each frame as a recorded picture, with Graphite promise images for the
   window buffers. The first is smaller; the second also takes drawing off the executor.
   [executor.md](../library/executor.md) asks for measurements before adding threads.
3. **Redraw.** Recommended: buffer-age damage (3 above). Redrawing the whole screen every
   frame is simpler and, extrapolating from `graphitepresent`'s parts, would take the GPU
   about 2 ms for a screen of tiled windows at 200 MHz, but it would do that for every
   pointer movement.
4. **Resampling.** The CPU path draws an outdated buffer unscaled because resampling was
   slow, and resamples a buffer committed at another scale with nearest-neighbor filtering.
   Recommended: keep the outdated-buffer rule, which is about showing content the client is
   about to replace, and use linear filtering on the GPU for buffers committed at another
   scale, where it costs nothing extra. The CPU path keeps nearest-neighbor.

## Risks

- **Sharing the display.** A Vulkan program that takes the display, as the suite's
  `vkpresent` and `graphitepresent` do, leaves its last image showing until the compositor
  presents again, and nothing tells the compositor it lost or regained the screen. The CPU
  path has the same gap. A display notice of who is showing would close it.
- **The compositor loads Mesa.** RADV and Graphite add startup time (opening the display
  took 70 ms in `graphitepresent`) and memory to a process every boot runs, and window
  buffers count against its GPU context's quota (1 GB of system memory).
- **A client can change its buffer while it is sampled.** It garbles only its own window,
  as it can on the CPU path.
- **Shared memory export is new.** Export and import have been exercised only for frame
  buffer blobs, the WSI's and the suite's; window images would be system memory with CPU
  access, which has been mapped but never exported.
- **The clock.** At the SMU's 200 MHz, how much sampling linear system memory costs is
  unmeasured; phase 2 measures it.
