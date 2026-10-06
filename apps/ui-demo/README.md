# Skia drawing demo

Run these commands from the DesktopOS shell:

```sh
ui-demo
ui-demo --scene=paths
```

Resize the window, press Space to pause/resume, and use the close button to exit.
The scene contains opaque rectangles, clipped text and a moving object. The paths
scene adds antialiased curves, a translucent gradient blended into the opaque
window, a rounded outline and a transform. Drawing uses Skia in both scenes.
There is no toolkit, retained control tree, shaping or text editor.

[application.h](application.h) owns the window and event loop.
[drawing.cpp](drawing.cpp) paints into a caller-owned `SkCanvas`, independently of
pixel mappings and window transport. The [CPU adapter](drawing_raster.cpp) wraps
an acquired frame and completes drawing before commit. Text uses the shared
[Skia/FreeType integration](../../library/drawing/README.md).

Every acquired frame is completely initialized. Animation damage covers the
previous and current clipped object bounds; configuration/playback changes use
full damage. The animation advances one step per answered commit, which composing
on the GPU gives at the refresh that shows the frame. Where an answer comes sooner, as
on the CPU path, a step also lasts at least 16,000 microseconds from when painting
began. Slow frames reduce the update rate.
Paused mode waits for input/configuration without periodic redraws. Stop/drain/close
preserves pending operation storage. See the
[window frame contract](../../services/windows.md#client-frames).

## Tests

```sh
meson test -C build-aarch64 'Skia drawing' --print-errorlogs
```

Host tests run both scenes at scales 120, 150, 180 and 240, from tiny clipped
windows through 640×420 logical pixels. They check row padding and guards, full
initialization, partial-damage reconstruction, invalid storage and viewport
clipping of transformed paths. Recording tests paint without a pixel target,
destroy the scene and font faces, and then replay the retained picture. Output
must match direct drawing at every scale.

The host executable writes PPM previews:

```sh
build-aarch64/apps/drawing-test /tmp/skia.ppm
build-aarch64/apps/drawing-test /tmp/skia-paths.ppm paths
```

Target tests run both scenes against controlled presentation: pause during a
pending frame, absent paused submissions, resize while paused, resume, then close
during presentation. They also launch finite demos against the real compositor.
Run both architectures with default and alternate devices:

```sh
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --hardware
tools/run.py test x86_64 --headless
tools/run.py test x86_64 --headless --hardware
```

Select fractional scale with `Settings set system.display.scale 1.5` in the booted
system, which the compositor applies when it is saved; `Settings reset
system.display.scale` restores 2.0. Captured output
is `build-<arch>/run.log`. Interactive QEMU resizing, pause/resume, close and Terminal
feel remain manual checks.

## Measurements

```sh
ui-demo --frames=120
ui-demo --scene=paths --frames=120
```

Finite runs report complete paint and awaited commit means separately, including
cold initial drawing. Acquisition, font setup, pacing waits and the later memory
query are excluded. The final snapshot reports whole-process resident, private
and page-table pages, not renderer heap peaks. Pixel storage is reported separately
for two presentation buffers. Completion includes compositor/display work and
supplies no physical-vblank or input-latency guarantee.

The [historical CPU comparison](measurements.md) records its source revision and
configuration. Its renderer comparison code is available in that revision; the
current demo has one rendering path. Those measurements do not describe the
current Skia compositor or predict GPU performance. GPU ownership and accelerated
presentation remain [platform work](../../library/ui.md#rendering-and-text).
