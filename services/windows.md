# Windows and composition

The Compositor owns the display framebuffer. Clients render into shared pagesets
and submit them through the [Window interface](compositor/window.capnp).
The Console is one client; the test suite also creates windows.

| Component | Responsibility |
|---|---|
| `Scene` | Combine window buffers into damaged output regions |
| `Layout` | Place windows and constrain movement and resizing |
| `Frame` | Draw borders, captions and buttons |
| `Seat` | Track pointer state, grabs and input focus |
| Compositor service | Serve clients and coordinate display flushes |

Scene, layout, frame and seat logic can be tested on the host without a display
service. Pixel data remains in shared memory; RPC carries configuration, buffer
identifiers and damage rectangles.

## Coordinates and scaling

Window dimensions and input coordinates use logical units. Scale is an integer in
120ths: 120 means 1.0, 180 means 1.5 and 240 means 2.0. Buffer dimensions and damage
use pixels. Use the shared conversion helpers so allocation and rendering agree
on rounding.

Clients report the scale they rendered at. When it differs from the output scale,
the compositor resamples. The Console recreates its font faces at the configured
scale while retaining mapped font files. Logical units provide density-independent
layout; the configured scale does not itself measure a display's physical density.

## Window and buffer lifetime

`createWindow` returns a dedicated channel. A window becomes visible after its first
accepted commit and is destroyed when the channel closes. A process may hold several
windows.

`configure(since)` returns immediately when the supplied generation differs from
the current one; otherwise it waits for a change. A resize or layout change updates
the content dimensions and generation.

`acquire(width, height)` allocates a buffer in the compositor and returns its ID,
pageset, size and stride. The compositor knows the allocation size directly;
received pageset handles do not provide a size query. Clients must use the returned
stride rather than assume tightly packed rows.

`commit` submits a buffer, render scale, configuration generation and damage list
as one operation. A stale generation cannot replace a frame for the current
configuration. The reply identifies released buffers and provides pacing after
presentation work completes. For tear-free rendering, clients reuse only released buffers. Recommitting the
current buffer is allowed; single-buffer clients such as the Console accept that
the compositor may read it during a write. `release` disposes of a buffer when permitted by its lifetime.

Damage is clipped to buffer bounds. It describes pixels the client changed, avoiding
an extra logical-to-pixel conversion in the receiver. The display driver provides
no vblank event: completion follows the device flush, not a guarantee that a physical
panel has scanned out the frame.

## Layout and decorations

Clients receive content dimensions and do not set screen positions. Layout owns
placement. A user drag is interpreted by Seat and constrained by Layout: minimum
size, output bounds and an accessible caption. Frame geometry is converted to output
pixels before insetting content, avoiding inconsistent rounding along shared edges.

Frames use a classic raised border, gradient caption and minimize/maximize/close
buttons. Minimize is drawn but has no action because there is no taskbar. The icon
is shared by all windows. Metrics live in the frame code rather than in the protocol.

Pressing a frame edge or caption starts a grab that persists until release, including
outside the window. Caption buttons activate on release over the originally pressed
button. Content drags likewise retain their target during the grab.

Close produces an input event. The client can finish work or decline; the compositor
does not force termination. Closing the channel removes the window and schedules
repainting even if no further commits arrive.

## Input and current limits

Keyboard focus follows layout; pointer focus follows hit testing and grabs.
`Window.input` waits for events. A client that stops reading loses oldest queued
events rather than blocking other windows. Pointer coordinates are whole logical
units, so sub-unit precision is lost at higher scales.

The Compositor draws one software cursor after the scene. The pointer protocol
supports relative and absolute motion; the default QEMU configuration supplies a
tablet. Key repeats are forwarded from the device.

Current limits include one output, opaque window buffers, CPU rendering, no direct
scanout, no hardware cursor, no client-selected cursors, no popups or subsurfaces,
no minimize action and no click-to-focus policy. Multiple terminal sessions also
need a terminal/session API; creating another window alone does not create one.
