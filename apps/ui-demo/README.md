# Skia drawing demo and CPU comparison

Run these commands from the DesktopOS shell:

```sh
ui-demo
ui-demo --scene=paths
ui-demo --renderer=native
```

Resize the window, press Space to pause/resume, and use the close button to exit.
The default is Skia, the selected general drawing engine for the
[DesktopOS-owned UI framework](../../library/ui.md). The native renderer remains
an explicit comparison/reference mode. Both backends draw the same logical scene:
opaque rectangles, clipping, FreeType text and a moving object. The optional Skia
scene adds antialiased curves, a translucent gradient blended into the opaque
window, a rounded outline and a transform. That scene is a capability check, not a like-for-like speed comparison.
There is no toolkit, retained control tree, shaping or text editor.

[application.h](application.h) owns the window and event loop.
[drawing.cpp](drawing.cpp) emits the scene's commands through the small demo-only
[ScenePainter](scene.h) interface. The [native](drawing_native.cpp) and
[Skia](drawing_skia.cpp) implementations share those comparison commands.
`SkiaScene::paint` draws into a caller-owned `SkCanvas`, including the additional
paths through Skia's API. It needs no pixel mapping or window lease. The separate
[CPU adapter](drawing_raster.cpp) wraps the acquired frame as opaque BGRA and
finishes synchronously before commit. Both renderers use the existing FreeType
faces; Skia retains owned A8 image masks. This
measures Skia image-mask drawing, **not Skia's text/glyph-atlas implementation**.
Font changes recreate the scene and its masks. Recorded Skia commands retain the
images they need after the scene and FreeType faces are destroyed.

Both use the [window frame contract](../../services/windows.md#client-frames).
Every acquired frame is completely initialized. Animation damage covers the
previous and current clipped object bounds; configuration/playback changes use
full damage. A monotonic deadline 16,667 microseconds after painting began and
awaited commit completion pace animation. Slow frames reduce the update rate.
Paused mode waits for input/configuration without periodic redraws. Stop/drain/close
preserves pending operation storage.

GPU rendering remains a goal. Scene commands require no CPU pointer or window
channel. Native UI drawing can use Skia's API directly; `ScenePainter` exists only
for the controlled comparison and does not constrain future UI drawing features.
The current presentation adapter is explicitly a CPU implementation; a future GPU
backend needs resource import/export and render/release fences, not a CPU readback
hidden behind this interface. See [rendering direction](../../library/ui.md#rendering-and-text).
Skia-specific types stay out of service protocols. See the [pinned port and build
configuration](../../ports/skia/README.md).

## Tests

```sh
meson test -C build-aarch64 'native drawing' --print-errorlogs
```

Host tests run native, Skia and the Skia capability scene at scales 120, 150, 180
and 240, from tiny clipped windows through 640×420 logical pixels. They check row
padding and guards, full initialization, exact partial-damage reconstruction within
each backend, rejected invalid storage and viewport clipping of transformed paths.
The shared scene permits at most two levels of difference per RGB channel between
backends for coverage blending; the ignored top byte is excluded from that check.
Recording tests draw both Skia scenes without a pixel target, destroy the scene
and font faces, then replay the retained picture. Output must match direct drawing
at all four scales, including row padding and guards.

The host executable writes PPM previews:

```sh
build-aarch64/apps/drawing-test /tmp/native.ppm
build-aarch64/apps/drawing-test /tmp/skia-paths.ppm paths
```

Target tests run both actual application backends against controlled presentation:
pause during a pending frame, absent paused submissions, resize while paused,
resume, then close during presentation. They launch the default Skia and explicit
native modes for 120 frames against the compositor, smoke-test `--scene=paths`
without a renderer override, and run the paired CPU benchmark. Native/Skia use the same window
transport and full-initialization policy.

The target matrix covers aarch64/x86_64, default/`--hardware` devices and scales
240/180. For each architecture, select a scale and run both device configurations:

```sh
meson configure build-aarch64 -Ddisplay_scale=180
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --hardware
```

Use `x86_64` for the other architecture and `240` to restore the default scale.
The captured output is `build-<arch>/run.log`. Host previews have been visually
inspected. Interactive QEMU resizing, pause/resume, close and Console feel remain
manual checks; automated tests establish pixel and event-loop behavior.

## Measurement method

```sh
ui-demo --compare
ui-demo --renderer=native --frames=120
ui-demo --renderer=skia --frames=120
```

The same paired CPU benchmark also runs on the host:

```sh
build-aarch64/apps/drawing-test --compare
```

[comparison.h](comparison.h) tests 317×241 and 640×420 logical images at scales
120/150/180/240, with seven pixels of row padding. For each size/scale, both backends
paint the same twelve animation positions into the same allocation, alternating
which backend runs first. Twelve paired warmup frames precede sixty measured
pairs. The shared FreeType faces and Skia mask cache are warm. Full-size pixel
allocation, font loading, checksum calculation and reporting are outside the
timed sections. Surface wrapping,
command generation, complete painting and wrapper destruction are inside. Checksums
observe output. Mean, upper median (sorted sample 31 of 60) and nearest-rank p95 are reported
in microseconds.

The 120-frame window runs report complete paint and awaited commit means separately.
Those include cold initial drawing and changing animation positions; acquisition,
font setup, pacing waits and the later memory query are excluded. Commit completion
includes compositor/display work, with no physical-vblank or input-latency claim.
These window runs are sequential, not alternately paired, so their timings are
supporting observations rather than the controlled CPU comparison.

Pixel storage is `stride × height` for the comparison and twice that for normal
window presentation. The final window snapshot reports resident, private and
page-table pages for the whole process, including runtime, fonts and mapped shared
buffers. It is not a renderer heap peak or a per-renderer allocation count. Both
window modes load the same executable and Skia shared library; resident pages depend
on what was touched. Library file sizes are separate from runtime memory.

Results and validation commands are recorded in [measurements.md](measurements.md).
CPU results do not predict GPU speed, real display latency or the cost of a complete
toolkit. This comparison does not evaluate Skia shaping, its own font rasterizer,
text blobs, GPU glyph atlases, buffer-age painting or driver acceleration.
