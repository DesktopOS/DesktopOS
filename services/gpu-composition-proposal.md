# Proposal: composition on the GPU

**Status: proposal, accepted 2026-09-30 with the recommendations below.**
- Phase 0: done. The compositor records its passes, the suite's `measureComposition`
  reports them (see [Measuring composition](windows.md#measuring-composition)), and the
  laptop's figures are under [The CPU baseline](#the-cpu-baseline).
- Phase 1: done. `Scene::composite` draws into a canvas the caller provides, and a window's
  `Buffer` carries an `SkImage` the backend made. The CPU path's image reads the window's
  pageset in place.
- Phase 2: done. `drawing::VulkanSharedImage` and libgpu's `desktop_gpu_resource_pages`
  make a window buffer the GPU samples in place. The suite's shared image check passes on
  the laptop; see [Sampling shared images](#sampling-shared-images).
- Phase 3: done. The laptop composes on the GPU (see [Backends](windows.md#backends)):
  startup selection, shared buffers from `acquire`, buffer-age damage, synchronous presents
  and the fallback. Its figures are under [The GPU backend](#the-gpu-backend).
- Question 2 is answered with a non-blocking present (see [Backends](windows.md#backends)):
  the WSI presents from a thread of its own, the swapchain has three images, and the
  compositor answers a pass's commits when `VK_KHR_present_wait` says its present is on the
  screen. See [Presenting without blocking](#presenting-without-blocking).
- Question 4 is answered as recommended: on the GPU a buffer committed at another scale is
  resampled with linear filtering, and an outdated one is still drawn unscaled. The CPU path
  keeps the nearest pixel. No client using the window library draws at another scale, so
  only the scene host test exercises it.

The compositor draws the screen with Skia on the CPU and flushes damaged rectangles to the
display ([windows.md](windows.md)). On the laptop the AMD driver can now show Vulkan
swapchain images drawn by Skia Graphite, in the GPU's tiled layout, one a frame at
60 Hz ([presentation proposal](../drivers/presentation-proposal.md)). This proposal has
the compositor draw with Graphite and present through that path where it can, and keep the
CPU path everywhere else. Client programs keep drawing on the CPU; GPU-drawn clients are a
later proposal.

## Where things are

- **Scene** ([scene.h](compositor/scene.h)) composites windows, chrome and the cursor
  into whatever `SkCanvas` the caller passes to `composite`. It draws each window with the
  `SkImage` in its `Buffer`. The Screen makes the canvas, as a raster surface over the
  framebuffer. The window service makes the images, as raster images over each buffer's
  mapping (`drawing::borrowRaster`). Frames, captions, glyphs, icons and the cursor are
  ordinary Skia drawing. Glyphs are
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
- **The GPU side** on the laptop: `drawing::VulkanDisplay` owns a swapchain of three images.
  `present` queues an image, `waitForPresent` says when it is on the screen, and the
  display's GPU is also a Vulkan
  device the compositor can use ([drawing library](../library/drawing/README.md#presenting)).
  `graphitepresent`'s compositor-shaped frame, with overlapping windows and shadows this
  compositor does not draw, takes the GPU 3.23 ms at the 200 MHz clock the SMU keeps for
  that load. The compositor's own startup probe of Venus blob mapping (`probeGpu`) is the
  only GPU code it has.
- **The CPU compositor on the laptop** is measured below.

## The CPU baseline

`measureComposition` in the x86_64 test build on the laptop (Ryzen with Vega 8, firmware's
1920x1080 scanout at a scale of 240/120, kept log of 2026-09-30). The suite's window and
the Console were each 948x1028, side by side. Medians:

| Workload | Passes | Pixels | Drawing | Presenting | Answered after |
| --- | ---: | ---: | ---: | ---: | ---: |
| The whole window, 60 commits | 61 | 974,544 | 1,074 us | 1,087 us | 2,236 us |
| A line of text, 60 commits | 60 | 37,920 | 71 us | 65 us | 194 us |
| A 32-pixel square, 60 commits | 60 | 1,024 | 42 us | 47 us | 145 us |
| The whole screen, 60 redraws | 60 | 2,073,600 | 2,335 us | 1,422 us | 3,814 us |
| `ui-demo`, 120 frames | 100 | 13,056 | 54 us | 61 us | — |

A window's content is drawn at about 1.1 ns a pixel. A whole-screen redraw is little more
than its two windows' content, about 2.2 ms at that rate. Two things drawn outside the
content used to add 4 ms: the background filled across the whole screen before the
windows were drawn over it, and each caption's gradient evaluated on every redraw. The
background is now filled only where no window is. Each caption's gradient is drawn once
for its size and state and then copied. Presenting is not proportional to pixels. It took
1.4 ms for the whole screen, barely more than for half of it.

`ui-demo` (paint mean 2.9 ms a frame at 948x488) changes little of its window each frame.
The largest of its passes, 1,036,800 pixels, was a layout change when it opened or closed.
That pass took 1.8 ms to draw.

When the window opened, the pass covered the whole screen and took 2.9 ms to draw.

## Sampling shared images

The suite's shared image check on the laptop (x86_64 test build, kept log of 2026-09-30,
graphics clock at the SMU's 200 MHz as `graphitepresent` reported in the same run). A
1920x1080 shared image had rows of 7,680 bytes, packed, in 8,294,400 bytes of write-back
system memory. Both patterns written through the pages were drawn exactly: the one written
before the first draw, and the one written after Graphite had moved the image to a
sampling layout. Drawing the image over a 1920x1080 surface, unscaled with `kSrc`, took
the GPU a median of 1,770 us (1,733 to 1,839 over 59 frames). Drawing the same pixels from
a texture Graphite made took 1,549 us (1,379 to 1,745). Sampling in place costs about 14%
more than a texture in the GPU's own layout, a quarter of a millisecond for a full screen,
and it saves copying a commit's damage. That answers question 1 for sampling in place.

What this means for the backends:

- **Throughput is not the reason to move.** A whole-screen redraw takes the CPU path
  2.3 ms to draw and 3.8 ms until it is answered, a quarter of a 60 Hz frame.
  `graphitepresent`'s busier frame took the GPU 3.2 ms at 200 MHz. The CPU path's cost
  follows the damage, and small changes take tens of microseconds.
- **A synchronous flip is the largest cost.** On the CPU path a small commit is answered in
  under 0.2 ms. On the proposed GPU path it would wait for the flip, and `vkpresent`'s
  presents took about 16.5 ms. That would make a client typing one character wait up to a
  frame. [Question 2](#questions-for-review) needs answering before phase 3 ships, not
  after.
- **What the GPU does buy** is compositor CPU time for large damage, linear resampling
  (question 4), and frames that change only on the flip. None of these has been measured
  on the CPU side yet.

## The GPU backend

`measureComposition` on the laptop with the compositor on the GPU, in the same
configuration as [the CPU baseline](#the-cpu-baseline) (kept log of 2026-09-30, graphics
clock at 200 MHz). "Drawing" is recording on the CPU. "Presenting" is from submitting to the
image being on the screen, and the GPU time is the frame's own. Medians:

| Workload | Pixels | Drawing | GPU | Presenting | Answered after | CPU path answered after |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| The whole window | 974,544 | 124 us | 1,260 us | 15,589 us | 15,839 us | 2,236 us |
| A line of text | 75,840 | 165 us | 242 us | 15,553 us | 15,844 us | 194 us |
| A 32-pixel square | 2,048 | 166 us | 156 us | 15,553 us | 15,843 us | 145 us |
| The whole screen | 2,073,600 | 1,000 us | 2,223 us | 15,529 us | 16,632 us | 3,814 us |
| `ui-demo`, 120 frames | 13,312 | 73 us | 164 us | 5,903 us | — | — |

A line or a square draws twice its own pixels, since each is drawn once where it changed
and once as the other swapchain image's catch-up. The compositor's CPU time for a
whole-screen redraw fell from 3.8 ms (drawing and flushing) to 1.0 ms of recording.
That is the work taken off the CPU. The GPU drew the whole screen in 2.2 ms.

Every commit now waits for the flip, about a frame, where the CPU path answered a small
one in under 0.2 ms. A client drawing flat out runs at the display's rate; `ui-demo`'s
commits took a mean of 5.3 ms against 0.2 ms on the CPU. In that run the compositor
itself was blocked while it waited, which was question 2.

The first whole-screen redraw on the GPU took 20.7 ms, with Graphite multisampling
paths: a pass that drew the frames' icons and the cursor rendered the whole screen
multisampled. Drawing paths from an atlas instead (`VulkanContext::Paths::kAtlas`)
brought it to 2.2 ms.

## Presenting without blocking

On the laptop (kept log of 2026-09-30), with presents queued and the compositor answering
commits when they reach the screen, the suite passes. While `ui-demo` animated,
54,548 `Compositor.passes` calls made one after another were answered after a median
of 32 us (29 us to 2.7 ms). Before, each GPU pass kept the compositor from answering
anything for about 15.5 ms while it waited for its flip. Commits are still answered once
their frame is on the screen, a median of 15.8 ms, so a client that waits for each commit
runs at the display's rate. `vkpresent` presented 120 frames a median of 16.6 ms apart.
`graphitepresent` now waits in its acquire (median 15.8 ms) instead of in its present
(0.56 ms), 16.6 ms apart.

That run recorded no GPU time for passes. A pass that drew is followed by one that drew
nothing and shares its present, which kept the time from being assigned. That is fixed,
and the figures in [The GPU backend](#the-gpu-backend) stand.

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
   Linear textures in snooped system memory sample about 14% more slowly than Graphite's own
   textures (see [Sampling shared images](#sampling-shared-images)), which is too little
   to justify a copy per commit.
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
  path has the same gap. On the GPU path the gap runs the other way too: a `Display.flush`
  from anyone else, such as the suite's display test, flips to the firmware's surface, which
  the compositor no longer draws, until the compositor presents again. The garbled second
  that went with it on the laptop was the display pipe underflowing when the test blanked it
  mid-frame. Blanking in the timing generator's order fixed that (e18811fb), and the run of
  2026-09-30 after it logged no underflow. A display notice of who is showing would close the
  rest.
- **The compositor loads Mesa.** RADV and Graphite add startup time (opening the display
  took 70 ms in `graphitepresent`) and memory to a process every boot runs, and window
  buffers count against its GPU context's quota (1 GB of system memory).
- **A client can change its buffer while it is sampled.** It garbles only its own window,
  as it can on the CPU path.
- **A shared buffer outlives its client's mapping only if the compositor makes it.** The
  driver revokes a resource's pageset when the resource is destroyed. A client still mapping a
  window image the compositor freed would fault, where today it keeps its own reference to
  the pages. The GPU backend has to free a window's images only once the client has let
  them go or its channel has closed.
- **Shared memory export is new.** Export and import have been exercised only for frame
  buffer blobs, the WSI's and the suite's; window images would be system memory with CPU
  access, which has been mapped but never exported.
- **The clock.** The SMU keeps the graphics clock at 200 MHz for this load. At that clock,
  drawing one full-screen window buffer takes the GPU about 1.8 ms, so a screen of windows
  costs a few milliseconds a frame unless the clock rises.
