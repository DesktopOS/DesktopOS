# Skia drawing support

The demo, Terminal, [UI toolkit](../ui/README.md) and compositor draw with the pinned
[Skia port](../../ports/skia/README.md).
Scene and chrome painting use `SkCanvas` directly. The support library supplies
text over Skia's text stack and an explicit CPU surface adapter, not another canvas API.

[`drawing::Icons`](../../user-include/drawing/icons.h) reads the vector icon sets compiled from
SVG at build time; see [icons](../../icons/README.md) for the format, the SVG profile and palettes.

[`drawing::wrapRaster`](../../user-include/drawing/raster.h) wraps borrowed opaque
BGRA pixels with a byte stride. It returns an empty surface for invalid storage.
The writable allocation must outlive the surface. Raster drawing completes
synchronously; destroy the surface before committing, reusing or unmapping its
storage. The Terminal keeps a surface over its private image and destroys it before
resizing that image. Scrolling temporarily holds a full-image Skia snapshot so
the source stays unchanged during the overlapping draw. That adds pixel storage
beyond the private image and two presentation buffers. Window frame copies and
compositor buffer release follow the
[presentation contract](../../services/windows.md#client-frames).

`drawing::borrowRaster` in the same header makes an `SkImage` of borrowed pixels. The image
reads them in place on every draw, so writes appear in the next draw. The storage must
outlive every draw of the image. The compositor draws window buffers this way.

The compositor retains each submitted buffer until its release boundary. Raster
images borrow its mapping; GPU images retain the shared resource through completion.
See [composition backends](../../services/windows.md#backends) and the
[UI architecture](../ui.md#rendering-and-text).

[`drawing::toneMap`](../../user-include/drawing/tone.h) is the color filter that draws an image in a
PQ or HLG color space within an ordinary canvas's range, on the CPU or the GPU. The compositor
draws HDR windows through it; see [HDR](../../services/color.md#hdr).
[`drawing::Cube`](../../user-include/drawing/cube.h) is a conversion between color spaces, through
such a filter or without one, as a table, for converting many pixels on the CPU.

## Text

[`drawing::Text`](../../user-include/drawing/text.h) is one line of text in one font at one size,
drawn through Skia's text stack ([text](../text.md)). `Text::open` takes a family, bold or regular
and an em size in pixels, which need not be whole (`window::emPixels` gives a logical size's at a
scale exactly), and is null when the family is not installed; a bold the family lacks is
its nearest style. `draw` shapes the whole string with HarfBuzz, so kerning and ligatures apply and
right-to-left runs are reordered, and characters the font lacks are drawn from other installed
fonts. It returns the pen after the text, rounded to a whole pixel, as `measure` does without
drawing. Shaped strings are kept, up to 512 of them before the set is dropped, so redrawing and
remeasuring the same labels shapes nothing new. `draw` of one character is unshaped, as a terminal
cell is. `inkTop` gives how far a character's ink rises above the baseline. `metrics` gives the
ascent, descent and line height in whole pixels, and the advance of a zero, which is a cell's width
in a monospaced font.

A `Text` opened with `Figures::Tabular` shapes with OpenType's `tnum` feature, which selects
figures of one width in a font that has them and is ignored by one that does not, and with kerning
off over each run of the figures 0 to 9, so no pair with a figure in it is kerned. Of the bundled
fonts, most draw their default figures at one width already, but Arimo and Tinos have no `tnum`
and kern 1 against 1, and Caladea's and Gelasio's default figures are proportional; tabular text
lines all of them up. Letters are kerned as usual.

Fonts are chosen a grapheme cluster at a time, so a cluster is shaped whole in one font: a letter
and its marks, or an emoji sequence joined by zero-width joiners, which the emoji font draws as one
picture. A cluster the requested font cannot draw comes from the font manager's fallback, as does
one with an emoji presentation selector (U+FE0F) even when the requested font has a glyph for its
character. Emoji are drawn in color from `Noto Color Emoji`, a COLRv1 font that Skia renders through
FreeType at any size ([fonts](../../fonts/README.md)).

Glyphs are rendered with grayscale antialiasing and FreeType's light hinting, which fits them to the
pixel grid only vertically, so baselines, x-heights and cap heights are crisp. Advances are the
font's own, unrounded, and glyphs are placed at quarter-pixel positions along the line, so a line's
width follows its size at every size and scale and only its end is rounded. Coverage is [corrected
for the text's color](../../ports/skia/README.md#coverage), which keeps light text on a dark
background from coming out thin. Skia keeps rasterized glyphs in its own cache, so recorded pictures
and blobs keep what they draw with after the `Text` is gone.

### Where fonts are found

[`drawing::installedFonts`](../../user-include/drawing/text.h) is the process's font manager:
`/User/Fonts` if the user volume has it, then `/Desktop/Fonts` ([layers.h](../../user-include/base/layers.h)),
read the first time anything asks; on the build machine, the tree's [fonts](../../fonts/README.md).
It is [the Skia port's manager](../../ports/skia/README.md#text): families and styles come from the
fonts themselves, by any family name they carry in any case, aliases and the order and languages
fallback goes by from each directory's `Families.txt`, and a family and style on the user volume
hides the system's. Only `.ttf`, `.otf` and `.ttc` files are read. `/Desktop/Fonts` is known from
[an index](../../ports/skia/README.md#text) its image is built with; `/User/Fonts` is scanned, so a
font added to or removed from it is seen by processes started afterwards. A file is mapped when its
font is first drawn, so every process that draws with it shares the pages.

Nothing guards a user font against its volume being removed or its file being replaced while it is
mapped: a process drawing with it may then fault, which is accepted rather than paid for with a copy
in every process.

The `system.appearance` fonts name a family. [`ui::installedFamily`](../../user-include/ui/fonts.h)
falls back to the schema's default family when the named one is not installed, so text is still
drawn when settings name a family that has been removed.

FreeType is configured in [ports/freetype](../../ports/freetype/modules.cfg) and built by
`external/meson.build` into `libskia.so`. The TrueType interpreter and autohinter are enabled.

## Pixel alignment

[`drawing::PixelGrid` and `drawing::edge`](../../user-include/drawing/pixels.h) align rectangular
fills and inside outlines under positive axis-aligned canvas scale and translation. Bounds snap
to the nearest device-pixel edge. Strokes use the nearest whole device-pixel width, at least one
pixel, and the same width on opposite sides. A one-unit rule is one pixel at 125%, two at 150%,
and two at 200%. Window extents still round outward through `window::pixelsFor`; a frame's
three-unit border is sized as one extent rather than a multiple of its rounded rule. Font sizes are
not rounded at all: `window::emPixels` gives the em exactly.

Rotation, skew, perspective and nonpositive scales retain logical geometry. Alignment records
ordinary canvas drawing commands and requires no CPU mapping. Icons are aligned as a whole, by
[fitting](#fitted-icons) them. Controls use the same stroke width for carets and focus rules.

## Fitted icons

At a fractional scale an icon's edges fall between pixels, and are drawn as gray fringes.
[`Icon::fitted`](../../user-include/drawing/icons.h) gives the icon with its straight edges moved to
whole pixels for one scale, as hinting does for a letter ([fit.cpp](fit.cpp)). `Icon::drawIn` fits an
icon to the canvas's scale and draws it in the middle of a cell with its corner on a whole pixel,
which is how the UI framework draws every picture and the compositor the glyphs and icons on window
frames. The pointer is drawn with `Icon::draw`, unfitted, because it moves.

The two axes are fitted separately. The places to move on each are the upright edges of filled
shapes and both sides of straight strokes. They get whole pixels together, by the cheapest choice of
all: first, lines of one width in units are one width in pixels; then, gaps are as even as they can
be; then, every edge is near where it was. The rest of each shape moves in proportion between the
places on either side of it, so a slope still meets the edge it met. A few rules follow from what
looks wrong otherwise:

- A symmetric icon stays symmetric. It is fitted by its first half, at whichever whole number of
  pixels, just above or below its size, lets the lines in its middle be in the middle.
- A contour without a straight edge, such as a circle, keeps its shape and is moved whole. Only
  straight strokes get a whole width; a curve or a slope keeps its own.
- A shape of right angles alone is drawn without antialiasing, which could only blur its corners.

Fitting cannot make a pattern even that has no even answer: teeth 1 unit wide and 1 apart are 1.67
pixels each at 167%. [Drawing an icon](../../icons/README.md#drawing-for-every-scale) says what to
draw instead.

## Motion and glass

[`drawing::Transition`](../../user-include/drawing/transition.h) is a value that eases to its target,
going on from where it is when the target changes. The compositor's effects and backlight and the
toolkit's animations move by it.

[`drawing::smokedGlass`](../../user-include/drawing/glass.h) is an image as it looks through smoked
glass, made on the canvas it is given, so on the GPU where that is one's. The compositor draws it
beneath [the desktop's own surfaces](../../services/windows.md#smoked-glass).

## Status marks

[`drawing::drawStatus`](../../user-include/drawing/status.h) draws the mark of a window's or a bar
item's [status](../../services/status.md), for the compositor's tabs and the bar alike.

## Vulkan

[`drawing::VulkanContext`](../../user-include/drawing/vulkan.h) owns a Vulkan instance, a
device on the first Vulkan 1.1 physical device with a graphics queue, and a Skia Graphite
context on it. It opens `libvulkan.so` only when created, so CPU-only programs never
load the loader. Skia chooses the instance extensions and device features it can use.
Memory comes from Skia's VMA-based allocator. Creation fails with a reason when there is
no loader, instance or device, which is the answer on every machine without a Venus GPU or
the laptop's AMD GPU.

`create` takes how Graphite draws anti-aliased paths. By default it multisamples, and a
pass that draws any path then renders its whole target multisampled. `Paths::kAtlas`
turns multisampling off, and paths are drawn into an atlas and copied from it. The
compositor uses that for its icons and cursor.

Drawing goes through a Graphite `Recorder` and `SkSurfaces::RenderTarget`. `readPixels`
inserts the recorder's work, reads a surface back and waits for the GPU; it exists for
screenshots, tests and measurement. The context is not thread-safe.

Graphite renders into a target the driver may compress, as RADV compresses with DCC, except in a
render pass with a draw that reads what is beneath it, such as a multiply blend, which reads the
target as an input attachment. Upstream gave every render pass that input attachment, which kept
RADV from compressing any; the [Skia port's patch](../../ports/skia/README.md#patches) limits it
to the passes that read.

### Shared images

`VulkanContext::makeSharedImage` makes a [`drawing::VulkanSharedImage`](../../user-include/drawing/vulkan.h):
a buffer the CPU writes and the GPU samples in place. The context enables
`VK_KHR_external_memory_fd`, and the memory is exported as an opaque descriptor. RADV
exports a dma-buf only for DRM format modifier tiling, and on DesktopOS both handle types
give the same descriptor. The image is linear `B8G8R8A8_UNORM` with its own dedicated allocation,
or for a plane of video samples (`Texels`), `R8_UNORM`, `R8G8_UNORM`, `R16_UNORM` or
`R16G16_UNORM`, sampled as opaque; the compositor samples a luma plane and a chroma plane together
as one YUV image ([buffers of video samples](../../services/windows.md#buffers-of-video-samples)).
Its memory is the first type that is host-visible, coherent and cached without being device-local,
which on the laptop is snooped system memory. Failing that it is any host-visible type.
`exportMemory` gives the memory as a descriptor, which on DesktopOS is the one libgpu's
`desktop_gpu_resource_import` opens, and libgpu's `desktop_gpu_resource_pages` then gives
the pageset behind it for another process to map. `rowBytes` is the image's row pitch.

Window pixels are opaque BGRX even though the Vulkan format has an alpha channel. The
Graphite wrapper forces sampled alpha to one, so the unused byte does not affect drawing
into transparent targets or blending. The shared-image check varies that byte independently
of RGB before and after the first draw.

The image is wrapped for Graphite once, in `PREINITIALIZED` layout, so what was written
before the first draw survives the first transition. Graphite then keeps the image in a
sampling layout, and the CPU goes on writing it there. Vulkan defines host access only in
`GENERAL` and `PREINITIALIZED`. The design relies on RADV laying out a linear image, which
has no compression metadata, the same way in every layout. The suite's shared image check
tests this by writing again after the first draw. Graphite owns the Vulkan image and its
memory, and frees them from its release callback once the `SkImage` is released and nothing
submitted still samples it. A submission sees host writes made before it. Writes made while
one runs may or may not be seen by it.

### Imported images

`VulkanContext::importImage` wraps an image another process drew for Graphite to sample, which
is how the compositor composes [buffers clients draw on the GPU](../../services/windows.md#buffers-drawn-on-a-gpu).
Its memory comes as a dma-buf descriptor, on DesktopOS the one libgpu exports, with its layout:
`B8G8R8A8` pixels, opaque `A2R10G10B10` ones, or a plane of video samples in one of the formats a
shared image's may have, a row pitch and offset, a DRM format modifier, and the modifier's memory
planes after the pixels, which hold the compression metadata of a layout with DCC. Each import
takes a descriptor of its own, so the compositor imports the two planes of a buffer of [video
samples](../../services/windows.md#buffers-of-video-samples) from one memory through two. Where the
device offers `VK_EXT_external_memory_dma_buf`, `VK_EXT_image_drm_format_modifier` and
`VK_KHR_image_format_list`, the context enables them. Import checks that the device samples the
layout, that the image is given as many memory planes as the device says the layout has, since Mesa
asserts against any other number, and that the image it describes, metadata included, fits in the
memory, whose size the caller gives from the memory's driver, not from whoever drew the image. Sampled alpha is one
unless the image is premultiplied, and a plane of samples is opaque. Graphite has
no tiling for DRM format modifiers and uses tiling only to choose which format features it
checks, so a tiled image is described to it as optimal, and the image as being in the general
layout, where the producer's writes are kept, rather than as undefined, from which the driver
would reset its metadata. Graphite then holds it in a sampling layout. The image is made to be
sampled only, and RADV keeps such an image compressed in every layout, so nothing here writes its
pixels or metadata. A layout with metadata is read correctly once the producer has moved the
image to Vulkan's present layout, which resolves its fast clears; the window system commits a
buffer only after that.

### Presenting

A context created with `VulkanContext::Use::kDisplay` also enables `VK_KHR_surface` and
`VK_KHR_display` on the instance and `VK_KHR_swapchain` on the device where they are
offered, and prefers a device that reports a display. Without them it still draws
offscreen. [`drawing::VulkanDisplay`](../../user-include/drawing/vulkan.h) then takes the
display named for the connector it is given, or the first with none, in its first mode on the
plane that shows it, which is what the [Mesa port's WSI](../../ports/mesa/README.md#presenting)
offers for each lit output where the AMD or Intel GPU or Venus drives the screen. A context can open one
for each output; each has its own recorder, and draws the context's images, such as shared
images wrapped on another recorder. `open` fails with a reason anywhere else.

The swapchain has the surface's minimum image count, at least two, in
`B8G8R8A8_UNORM`, or `A2R10G10B10_UNORM_PACK32` where the caller asks for ten bits and the display
offers them, with FIFO presentation. Each image is wrapped once as a Graphite surface on
a recorder the display owns, tagged with the color space the caller gives, sRGB by default, so
Skia converts what is drawn on it into that space. A frame is `acquire`, drawing on the surface it returns, then
`present`: this snaps the recording and inserts it waiting on a semaphore the acquisition
signals, moving the image to `PRESENT_SRC_KHR` and signaling a semaphore per image, then
submits and calls `vkQueuePresentKHR` on the context's one queue. A new acquire semaphore
is made each frame and destroyed from Graphite's finished callback, as Skia's own window
code does, so none is reused while a wait on it may be pending. The display asks for three
images. `present` queues the image and returns. `acquire` waits while every other image is
shown or queued, and `acquire(false, &busy)` returns at once instead. Where the device
offers `VK_KHR_present_id` and `VK_KHR_present_wait`, which a display context enables and
RADV does, each present has an ID. `waitForPresent` then waits for that ID to be on the
screen, from any thread. The display must be destroyed before its context.

Where the device offers `timestampComputeAndGraphics`, each frame's recording is timed on
the GPU with Graphite's elapsed-time statistic, which brackets its command buffer with
timestamp queries; each recording is submitted on its own, as that requires.

The display's recorder has an image provider, `VulkanUploads`. It uploads an image that is not
on the GPU the first time it is drawn, and draws the upload afterwards. Graphite drops a draw of
such an image otherwise, which is what the compositor's cached raster glyphs are. It keys uploads
by the image's unique ID, so an image drawn this way must not change afterwards; changing pixels
need a texture, such as a shared image. Each upload holds its image, and lasts while anything
besides the display holds it too; `trim` lets go of the rest, and past 64 MB of uploads the
least recently drawn go at once.

Graphite keeps what it drew with to use again: textures drawn into and buffers. Past a budget it
frees what nothing uses, least recently used first, and frees none of it on its own while under
it. The context and each recorder made with `recorderOptions()` have `VulkanContext::kBudget`
(96 MB, Chromium's figure for a machine with less than 4 GB); a display's recorder has
`VulkanDisplay::budget`, four of its images' worth and at least 32 MB, since what a frame draws
into besides its image is mostly the output's size. `memory()` gives what each keeps,
`trim(unused)` frees what nothing has used for that long, and `freeUnused()` everything nothing
uses, a display's atlases, glyphs and uploads included. Graphite counts a resource as used when
it learns it was let go, which a trim may be the first to learn, so a program that stops drawing
should trim twice, a little apart; see [GPU memory](../../services/windows.md#gpu-memory) for the
compositor's policy.
`finishedFrames` gives the count of frames finished and the last one's GPU time. The time
starts at the command buffer's first command, so it does not include waiting on the acquire
semaphore, which the DesktopOS WSI signals at once anyway.

[graphitepresent](../../apps/vulkan/graphitepresent.cpp), run by the suite, draws a
compositor-shaped frame through it: a full-screen gradient, and three moving windows, each
a shadow, a frame and a title bar around one GPU-resident 800x600 image drawn at scales 1,
1.25 and 0.75. It reports the time between presents, the time spent acquiring, recording
and presenting, and the GPU time of each frame whose finish its own present saw. Where the
device can time frames, it then presents 60 frames of each part alone and reports their GPU
times: clearing the screen, the gradient, and the shadows, borders, title bars and window
contents each over a cleared screen, then the whole frame again, to show whether the GPU's
speed changed over the run. On the AMD GPU it samples the graphics and data fabric clocks
every 2 ms during each, through a native context of its own. Last, it times a clear and
the whole frame drawn into a surface Graphite allocates, tiled as the driver chooses,
rather than the swapchain's image.

On the laptop (AMD Radeon Vega 8 through RADV, 1920x1080), in a suite run on 2026-09-29 with
commit 6cb1d5b4, opening the display took 73 ms and the first frame, which compiles each pipeline,
116 ms. After it, 239 frames were presented 16.57 to 16.69 ms apart (median 16.64 ms), one a frame
at 60 Hz. Per frame, acquiring took a median of 3 us, recording the drawing 84 us (at most 190 us),
and presenting 16.55 ms, which includes waiting for the GPU to finish the frame and for the flip.

With commit 9810cdd3, whose swapchain images are in the GPU's tiled layout (see the AMD driver's
[display engine notes](../../drivers/amdgpu/README.md#the-display-engine)), a run on 2026-09-30
gave the GPU a median of 3.23 ms a frame (3.05 to 3.54 ms). Alone, clearing the screen took
0.91 ms, the gradient 1.39 ms, and over a clear the shadows 2.10 ms, the borders 1.96 ms, the
title bars 0.99 ms and the window contents 2.24 ms. Clearing costs about what it does in a surface
Graphite allocates (0.83 ms).

With commit 2d4c8afa8 (production build `1650a28ce986`), whose swapchain images carry DCC and are
drawn compressed (see the AMD driver's [compressed surfaces](../../drivers/amdgpu/README.md#compressed-surfaces)
and the [Skia port's patches](../../ports/skia/README.md#patches)), three runs of `graphitepresent` on
the laptop on 2026-11-17 compared it with the same build under `RADV_DEBUG=nodisplaydcc`, whose
swapchain is tiled without DCC, and `RADV_DEBUG=nodcc`, which compresses nothing. Medians, in ms:

| GPU time | DCC | No display DCC | No DCC |
| --- | --- | --- | --- |
| A presented frame | 3.34 | 3.72 | 3.66 |
| Clearing the screen | 1.05 | 1.13 | 1.13 |
| The gradient | 1.79 | 1.83 | 1.87 |
| Shadows | 2.53 | 2.75 | 2.76 |
| Borders | 2.37 | 2.66 | 2.67 |
| Title bars | 1.52 | 1.59 | 1.60 |
| Window contents | 2.62 | 2.95 | 2.95 |
| The whole frame into a surface Graphite allocates | 2.32 | 2.31 | 2.93 |

Each presented 240 frames a median of 16.6 ms apart. The parts' times differ from the 2026-09-30 run's for
reasons this comparison does not separate, since much else changed between the builds.

Those times are at the graphics clock's 200 MHz minimum, with the data fabric at 933 MHz, as the
clock samples showed. Presented at 60 Hz the GPU is busy a fraction of each frame, which the SMU's
own policy treats as too little to raise the clock for; Linux's automatic level leaves it the same
choice. Frames submitted back to back, a sustained load, did raise it, to a median of 476 MHz and
at most 914 MHz.

The suite's [Graphite test](../../apps/testsuite/graphite.cpp) draws fills, an
anti-aliased circle and stroke, a gradient and a translucent rotated rectangle with the
CPU and with Graphite, and compares them: twice with a readback after each frame, then 20
frames submitted without waiting and one readback. Every result must match the CPU
drawing except at anti-aliased edges.

On 2026-09-26, `tools/run.py test aarch64 --headless --graphics vulkan` on UTM 5.0.6 (an
Apple M1 Pro host, TCG guest) created the context in about 400 ms. The first 256x256
frame, which compiles each pipeline, took 390 ms to draw and read back, the second 4.6
ms, and the 20 queued frames 37 ms in all. 435 of 65,536 pixels differed from the CPU
drawing by more than 16 in some channel, all at anti-aliased edges, with a mean
difference of 0.2 per channel, and x86_64 gave the same differences. Each figure is one
run, and the timings include synchronous readbacks.

`libdrawing.so` links `libskia.so` and is installed on the system volume. Neither is needed by the
boot archive.

Host tests cover text clipping and recorded-image lifetime, chrome clipping,
scaled partial composition and padded strides at scales 120, 150, 180 and 240.
Target tests exercise Terminal updates during pending presentation, scrolling,
cursor restoration, resizing, demo pacing and shutdown on both architectures and
device sets. Interactive appearance and input feel remain manual checks.
