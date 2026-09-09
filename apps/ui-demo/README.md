# Native drawing demo

Run `ui-demo` from the DesktopOS shell. Resize its frame, press Space to pause or
resume animation, and use the frame's close button to exit. The demo draws clipped
opaque shapes and FreeType text in logical coordinates. It recreates font faces
when scale changes and fully paints every acquired buffer.

[application.h](application.h) owns the window and event loop;
[drawing.cpp](drawing.cpp) paints a supplied pixel target without accessing window
transport. A later CPU renderer comparison can reuse the same presentation path.
There is no toolkit, retained control tree or text editor in this demo.

Presentation uses the [window frame contract](../../services/windows.md#client-frames).
Animation awaits commit completion and a monotonic deadline 16,667 microseconds
after painting began. Slow frames reduce the update rate. Pause cancels the timer;
input and configuration watches remain pending, with no periodic redraws. Changes
to size, scale or playback state submit full damage. Animation alone submits the
union of the previous and current clipped object bounds.

## Tests

`meson test -C build-aarch64 'native drawing'` checks clipping, row padding and
partial-damage output against full redraws at scales 120, 150, 180 and 240. The
host executable can also write a PPM image:

```sh
build-aarch64/apps/drawing-test /tmp/ui-demo.ppm
```

The target suite exercises the actual application against the window service with
controlled presentation completion. It pauses during a pending frame, checks that
submissions stop, resizes while paused, resumes, and closes during presentation.
It also launches `ui-demo --frames=120` against the normal compositor and checks
that the process exits successfully. This finite mode logs rendering measurements.

The full target matrix uses both architectures, both device sets and scales 240
and 180. For each architecture and scale:

```sh
meson configure build-aarch64 -Ddisplay_scale=180
tools/run.py test aarch64 --headless
tools/run.py test aarch64 --headless --hardware
```

Substitute `x86_64` for the other architecture, and `240` for the default scale.
The headless harness captures the metrics in `build-<arch>/run.log`.

Host-rendered output was visually inspected at scale 180. Interactive QEMU checks
of dragging/resizing and keyboard feel remain manual; automated tests establish
pixel and event-loop behavior rather than those subjective checks.

## Measurement method

Measurements below use one 120-frame run per configuration on 2026-09-09. QEMU
uses TCG, four virtual CPUs, 512 MiB RAM and a 2560×1920 display. Other builds and architecture
runs were active on the host. These are workload observations, not a comparison
between renderer libraries.

Paint time includes full-image initialization and drawing into the acquired
buffer. Commit time measures the awaited RPC, including presentation work; timer
waiting, acquisition and initial font loading are excluded. Pixel storage is
`2 × stride × height`, excluding font caches, allocation rounding, other process
memory and temporary buffers during resize. No input-latency or physical-vblank
claim is made. The pause test checks for absent submissions over a bounded interval;
it does not count kernel wakeups.

All eight target runs passed.

| Architecture | Scale | Devices | Buffer pixels | Mean paint (µs) | Mean commit (µs) | Pixel storage (bytes) |
|---|---:|---|---|---:|---:|---:|
| aarch64 | 240 | Default | 2544x1868 | 5,890 | 1,751 | 38,017,536 |
| aarch64 | 240 | Hardware | 2544x1868 | 6,546 | 1,592 | 38,017,536 |
| aarch64 | 180 | Default | 2543x1877 | 5,721 | 1,666 | 38,185,688 |
| aarch64 | 180 | Hardware | 2543x1877 | 5,757 | 1,606 | 38,185,688 |
| x86_64 | 240 | Default | 2544x1868 | 6,095 | 1,731 | 38,017,536 |
| x86_64 | 240 | Hardware | 2544x1868 | 5,539 | 1,843 | 38,017,536 |
| x86_64 | 180 | Default | 2543x1877 | 5,674 | 1,760 | 38,185,688 |
| x86_64 | 180 | Hardware | 2543x1877 | 6,189 | 1,583 | 38,185,688 |
