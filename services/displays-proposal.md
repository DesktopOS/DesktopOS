# Multiple displays (proposal)

This is a proposal for driving more than one display: the laptop's built-in panel and a monitor on
its HDMI port, displays that come and go while the system runs, and how workspaces, workspace
memory and the rest of the window model extend to them. Nothing here is built. What the
compositor does with its one display is in [windows.md](windows.md); the display protocol is
[display.capnp](../drivers/display.capnp); the laptop's display engine is described in
[the AMD driver](../drivers/amdgpu/README.md#the-display-engine).

## Recommendations in brief

- **A workspace lives on one output, and each output shows one of its workspaces.** Workspaces
  keep their trees, floating layers and application memory unchanged; outputs are viewports onto
  them. Nothing is ever reflowed or merged: a display going away moves its workspaces, whole, to
  another output, where they wait hidden.
- **Workspace numbers stay global**, so Super+3 reaches the same task docked or not.
- **Memory per set of connected displays**, kept automatically, as
  [window-management-proposal.md](window-management-proposal.md#decisions-for-what-is-ahead)
  decided: for each set, where the displays sit, and which workspaces each showed and held.
  Plugging the same monitor back in puts everything back.
- **A window is on exactly one output**, so it has one scale and one refresh rate. Scale becomes
  per output.
- **Closing the lid with a monitor lit is the panel leaving**, through the same path as unplugging.
- **The display protocol splits a controller from its outputs**: `Display` decides what can be lit
  together, and an `Output` is a screen with today's calls.
- **Build and test the whole model under QEMU first**, with virtio-gpu's multiple outputs, while
  the laptop work starts with detecting the HDMI monitor and reading its EDID, which risks nothing
  the panel shows.

## The model

### Outputs show workspaces

Each workspace belongs to one output, and each lit output shows exactly one of its workspaces.
Showing a workspace on one output leaves the others alone. A workspace's tree divides its output's
area below that output's panel, its floating windows are held inside that area, and fullscreen
covers that output only, so a video can fill the monitor while work goes on on the panel.

Three models were considered:

| Model | What switching does | When a display leaves | Verdict |
|---|---|---|---|
| A workspace spans every output | Changes every display at once | Its part of the arrangement must be merged into the rest | Rejected: a reference monitor changes on every switch, and leaving needs the reflow already ruled out |
| Only the primary output switches; others are fixed | Changes the primary only | The fixed display's windows must go somewhere | Subsumed: it is the recommended model with one workspace on the second output |
| **Each output shows one of its workspaces** | Changes one output | Its workspaces move, whole, to another output | **Recommended** |

The recommended model keeps every existing per-workspace rule, because the unit that moves is the
workspace: a tree's dividers are fractions, so it survives moving to an output of another size,
as it already survives a resize ([windows.md](windows.md#floating-windows)).

### Numbers and keys

Workspaces stay one ordered list with stable identifiers, each assigned to an output. Super+1 to
Super+9 keep counting the whole list, so a workspace's number does not change when displays come
and go. Each panel shows only its output's workspaces, with their numbers. The keys are built as
below ([windows.md](windows.md#workspaces)), and the panels per output and dropping a workspace's
button on another in step 6.

| Keys | Action |
|---|---|
| Super+N | Show workspace N on its output and focus it there |
| Super+Shift+N | Send the focused window to workspace N, wherever it is |
| Super+Ctrl+Left or Right | The previous or next workspace of the focused output |
| Super+Ctrl+D | A new workspace on the focused output |
| Super+Left, Right, Up, Down | As now, and past the edge of an output, the stack across it on the neighboring output |
| Super+Shift+arrow | As now, and past the edge, into the neighboring output's shown workspace |
| Super+Alt+arrow | Move the shown workspace to the output that way |

Moving a workspace to another output that would leave its own output with none swaps it with the
workspace shown there. Dropping a workspace's panel button on another output's panel moves it too,
as dropping a window on a workspace button sends the window.

Super+N for a workspace shown on another output focuses its window there, and the pointer stays
where it is.

### Focus and the pointer

The focused output is the one holding the focused window, or the panel or overlay that has focus.
New windows open there, as they open in the shown workspace now, and where an application goes
back to is looked up in that output's shown workspace. The launcher, HUD surfaces and key
notifications open on it.

Outputs sit in one logical coordinate space, each a rectangle of its logical size (its pixels
over its scale). The pointer moves through it in logical units, so it covers the same distance on
a panel at 200% as on a monitor at 100%, and crosses where two outputs share an edge; elsewhere it
stops at the edge. A newly seen display is placed to the right of the others with its top edge
level with theirs, until a person moves it. `Layout::adjacent`'s rule, the stack sharing most of
the edge, extends across outputs in this space.

The hardware cursor is shown by the output under the pointer and hidden on the others.

### One output per window

No window straddles outputs. A tiled window is in a workspace on one output; a floating window is
held inside its output's area. Dragging a floating window's caption into another output moves the
window to the workspace shown there once the pointer crosses, and a tiled window's drag offers the
stacks of every output as targets, through the same `Layout::dropAt`. Dialogs go with their parent,
as they do between workspaces.

So each window has one output, and the compositor configures it with that output's scale and paces
its commits by that output's refreshes. Moving a window to an output of another scale reconfigures
it, which the window protocol already carries; no client changes. A buffer from before the move is
drawn unscaled until the client commits one for the new scale, as after any reconfiguration
([windows.md](windows.md#coordinates-and-scaling)).

### Panels

The shell opens a panel on every output (`createWindow(role=panel)` naming the output). Each shows
its output's workspace buttons, which are its own drop targets, and its output's current window.
Every panel carries the clock, the status area and the bar items. Built in step 6, where the
current window is the one `Compositor.current` names, shown on the panel of the output it is on,
and a menu, slider or dialog opens on the panel it was asked from.

### Displays coming and going

A display leaving, whether unplugged, switched off, or the built-in panel's lid closed, takes its
output away. Its workspaces move to the primary output, hidden, in their order, keeping their trees,
and the workspace that was shown there is shown on the primary output only if it held the focused
window. An empty workspace that still has its default name is deleted rather than moved, so a
hotel television does not leave workspaces behind.

The primary output is the built-in panel while it is in use, and otherwise the first in use. It is
derived, not a setting, until there is a reason for one.

Some monitors drop hot plug detect when they go to standby. A display that leaves is held for two
seconds before its workspaces move; one that comes back within that time changes nothing.

A display arriving makes a new set of connected displays. Each set is named by the identities of
its displays, and the compositor keeps, for every set it has seen, which workspaces each display
held, in order, and which it showed, and once outputs can be arranged, where each display sits.

When a known set comes back, its record is applied: workspaces return to their displays, and an
arriving display shows what it showed. Workspaces made since the record was written stay where
they are, and deleted ones are skipped. For a set not seen before, workspaces on displays still
present stay, and each new display shows a new workspace. The record follows every change while the
set is connected, so it is always the last arrangement, as a workspace is
([windows.md](windows.md#where-windows-go-back-to)). Nothing prompts, and 16 sets are kept,
forgetting the least recently connected. The hold and the records are built as
[windows.md](windows.md#workspaces) describes.

Closing the lid with another display lit is the panel leaving; opening it is the panel arriving,
with the set's record putting its workspaces back. The machine goes on running as it does with the
lid open, on battery or AC: Power's [`lidClose`](power.md#the-lid) applies only while no other
display is lit, and [sleeping when idle](power.md#sleeping-when-idle) applies as always. Without
another display, closing the lid does what it does now.

### What applications remember

Nothing changes. Where an application goes back to and its float choice are per workspace, and a
workspace carries them to whichever output it is on.

### Settings and state

- `system.display.displays` holds each display's preferences by identity, the built-in panel's
  included: its scale and the mode it is lit at, which Settings' Display page sets,
  with each display's scale and mode decided as
  [windows.md](windows.md#coordinates-and-scaling) describes.
- A display without a scale of its own takes one from its EDID's physical size where the EDID gives
  one: its pixels per inch over about 110, the density of a desktop monitor at 100%, rounded to the
  nearest of the scales Settings offers and never below 100%. A 27-inch 2560x1440 monitor
  (109 per inch) comes out at 100%, a 27-inch 3840x2160 one (163) at 150%. Otherwise it takes
  `system.display.scale`, which Settings' Display page does not show.
- The per-set records are state, not preferences, and go beside the workspaces in
  `/User/State/Compositor/Workspaces.json`, written by `WorkspaceFile` as it writes them now.
  Settings' displays page moves displays through a new `Compositor` call rather than the settings
  store, as brightness goes through the compositor.
- `system.display.brightness` stays the built-in panel's.

### Later

- Mirroring, for a projector: one workspace on two outputs. It needs either composing twice or
  scaling one composition, and a choice of which output's size wins.
- A window shown on every workspace of its output, such as a call.
- A wallpaper per output, and an overview of every output's workspaces to drag between.
- An external monitor's brightness through DDC/CI, over the same I2C lines EDID is read from.

## The display protocol

Built in step 1: [display.capnp](../drivers/display.capnp) is the contract. `Display` is the
display engine, one per `display/N`: `outputs` describes each output (its connector, whether a
display is connected, its EDID, the modes it offers and the mode it is lit at), `configure` lights,
changes and puts out outputs all or none, `output` gives a channel speaking `Output`, which carries
the per-screen calls, and `accelerator` gives the GPU. A display taken away puts its output out,
and lighting it again is the caller's. [display/edid.h](../user-include/display/edid.h) reads
EDIDs, and its `identity()` names a display by maker, model and serial number. Each output keeps
its framebuffer for the driver's life, since a pageset cannot be revoked.

FirmwareFb and the AMD driver each serve one output, lit at firmware's mode. VirtioGpu serves every
scanout its device has, with QEMU's EDIDs.

`GpuResource.present` names the output it shows a blob on. libgpu's
`desktop_gpu_display_outputs` lists the lit outputs of the display a GPU was reached through,
and the Mesa display WSI ([wsi_display_desktop.c](../ports/mesa/wsi_display_desktop.c)) offers a
`VkDisplayKHR` for each, named by its connector, which `drawing::VulkanDisplay::open` takes by
that name. The compositor's identity for a display without a serial number adds the connector,
as `identity()` leaves to its caller.

Still ahead here: the AMD driver lights one connector at a time, over HDMI; see the laptop phases
below.

## The compositor

`Screen` in [compositor.cpp](compositor/compositor.cpp) is split into a desktop-wide part
(workspaces, seat, focus, windows) and an `Output` per output (its channel, framebuffer or
swapchain, `Scene`, `Pacing`, cursor plane, blanking and wallpaper image). Each output composes
on its own: a window is in the scene of the output its workspace is on, and that output's passes
carry its commits and answer them, so one output's refreshes do not pace another's windows.
`Workspaces` gives each workspace an output and keeps one shown on each, with the rule for an
output going away and the records of the sets of displays, tested on the build machine. The arrow keys, Super+Alt and dragging cross
output edges as [windows.md](windows.md#workspaces) describes. Each output has its own scale and
caption face; its windows are laid out in its own pixels and placed for input in the space every
output shares ([windows.md](windows.md#coordinates-and-scaling)). Outputs sit where a person puts
them on Settings' Display page ([apps/settings/README.md](../apps/settings/README.md#display)),
through `Compositor.placeOutput`, which `arrangement::arrange` ([arrangement.h](compositor/arrangement.h))
keeps touching and apart, and the record of the set of displays keeps.

On the GPU, every output composes there once lit: one `GpuDevice` holds the Vulkan context and the
window buffers, which every output samples in place, and each output has a `GpuBackend` of its
own with its swapchain, presents, pacing, cursor plane and direct scanout
([windows.md](windows.md#backends)). An output whose backend cannot open composes on the CPU.

## Testing under QEMU

QEMU's virtio-gpu takes `max_outputs`, reports each output's size and whether it is enabled, gives
an EDID for each, and raises a configuration change when any of that changes. `tools/run.py
--outputs N`, for a headless test run, gives the GPU N outputs and plugs a display into each, so
the suite's `useDisplay` lights the others, draws on them and puts them out. `tools/drive.py
--outputs N` gives each output a VNC server, its steps name an output with `head`, and its `plug`,
`unplug` and `resize` steps act on one. On 2026-11-16, under aarch64 and QEMU 11.1.3, unplugging
the first output put it out, and the compositor kept the screen's size and lit the output again
when a display was plugged back in.

What QEMU does, as those runs found:

- A VNC server per output (`-vnc unix:<path>,id=<name>,display=<device>,head=<n>`) resizes that
  output with SetDesktopSize, as the one server did.
- A size of 0x0 disables the output, and any other size enables it. QEMU passes a size on only
  when it differs from the last one asked for, and the first output starts with none asked for,
  which already reads as 0x0, so `unplug` asks for the present size first.
- An output QEMU shows but the guest has not lit is QEMU's 640x480 "Display output is not active"
  picture, which `screendump`'s `head` argument photographs like any other.
- QEMU passes every EDID as a kilobyte; the driver keeps the blocks the base block counts.

Still to settle: how absolute pointing maps with several outputs. A tablet not bound to a head gives
positions the guest cannot place on an output, and QEMU can bind a tablet to each head. One
absolute device spanning every output is the simplest rule for the product, with `drive.py`
working out positions from the arrangement.

Then, with step 3 and after:

- The suite's `useOutputs` asks the host fixture to unplug and replug the second output, through
  its VNC server, and checks that its workspace moves to the first output and comes back.
- The assignment and per-set rules are host tests; still to come, the arrangement's, and one or
  two golden images of a two-output desktop in `tools/drive`.

The GPU compositor's multiple outputs cannot be tested under QEMU, since it composes on the GPU
only on the laptop.

## The laptop

### What it has

From the laptop's video BIOS, as captured under Linux on 2026-09-27 and decoded on 2026-11-16:

| Path | Connector | Encoder | DDC/AUX line | Hot plug pin |
|---|---|---|---|---|
| 0 | eDP (the panel) | UNIPHY A | 1 | 1 |
| 1 | DisplayPort | UNIPHY B | 2 | 2 |
| 2 | DisplayPort | UNIPHY C | 3 | 3 |
| 3 | DisplayPort | UNIPHY D | 4 | 4 |

A fifth path holds the USB-C connector's lookup records. The integrated system information
table's external display list repeats paths 1 to 3, with an unidentified capability bit (`0100`)
on 2 and 3.

The HDMI port is path 1, behind a Parade PS8209 level shifter that identifies itself as a type 2
DP++ adaptor passing up to 600 MHz. The GPU sends it TMDS, HDMI's own signaling, from UNIPHY B and
reads the monitor's EDID over I2C on DDC line 2 rather than over AUX, so the panel's link training
does not apply. [The HDMI port](../drivers/amdgpu/README.md#the-hdmi-port) has what Linux did with
it, from the L0 capture.

The display engine has four pipes. The panel keeps the first in firmware's mode, and the driver
lights a connector's display on the second
([Limitations](../drivers/amdgpu/README.md#limitations)).

### What lighting it takes

Lighting a display firmware did not light is the mode set the driver has never done. Much of it is
what waking the panel already does from nothing ([Waking the display](../drivers/amdgpu/README.md#waking-the-display)):
the video BIOS's tables for the PHY, encoder and pixel clock through the interpreter, the display
clock through the SMU, the pipe's front end, and the stream. What is new:

- hot plug detect for the other pins, polled and then by interrupt;
- I2C on a DDC line, through the display engine's I2C engine as amdgpu does, for the EDID and the
  dual-mode adaptor's identification, which says how fast a TMDS clock it passes;
- the mode itself, from the EDID's timings, on a second timing generator and pipe, rather than a
  recorded configuration;
- TMDS rather than DisplayPort through the encoder and transmitter tables, an AVI infoframe, and a
  PLL rather than the DP DTO for the pixel clock;
- display clocks and data fabric minimums for two pipes, and `SetDisplayCount` 2;
- the pipes' delivery deadlines and the shared watermarks, computed for both displays together
  with amdgpu's own calculation for DCN 1.0
  ([Working out a schedule](../drivers/amdgpu/README.md#working-out-a-schedule)). The panel's pipe
  keeps the deadlines it was lit with: firmware's until the first suspend, then the
  calculation's for the panel alone.

### Laptop phases

- **L0, a Linux capture.** Taken on 2026-11-16 with
  [capture-display-linux.sh](../tools/capture-display-linux.sh), from the console and under
  Hyprland, with the Dell U2515H the laptop will drive first. Its traces are the known-good
  sequence for detecting, lighting, unplugging and replugging the monitor, and its DTN logs the
  deadlines, watermarks and clocks for the panel and the monitor together; see
  [The HDMI port](../drivers/amdgpu/README.md#the-hdmi-port).
- **L1, detection.** The driver lists every path, reads each hot plug pin, reads a connected
  display's EDID and adaptor identification, logs them, and logs whether firmware lit any other
  pipe at boot. It reports the monitor as a connected, unlit output. Nothing the panel shows is
  touched. Done on 2026-11-16 ([The other connectors](../drivers/amdgpu/README.md#the-other-connectors)):
  on the laptop the `displays` command listed the Dell with its modes, and unplugging and plugging
  it in were seen.
- **L2, first light.** The Dell at its 2560x1440, 241.5 MHz mode, which the PS8209 passes, on the
  second pipe as amdgpu used it, through the CPU framebuffer and `Output.flush`, with the deadlines,
  watermarks and clocks the capture recorded for the two displays together. Written on 2026-11-16,
  with the video BIOS's calls checked against the capture by replaying the laptop's image
  ([Lighting a connector](../drivers/amdgpu/README.md#lighting-a-connector)); not yet run on the
  laptop. Putting the display out on unplug, lighting it on plug through the compositor's
  rules, and lighting it again after a suspend are written with it, which leaves L4 and L6 to be
  tried rather than built. The suite's `useDisplay` checks that a connected output the compositor
  lit is at its preferred mode with a framebuffer, so a test build on the laptop with the monitor
  plugged in checks the lighting. Run on the laptop on 2026-11-17: the Dell lit and showed the
  wallpaper, and closing the lid moved the panel's windows there. Windows and the bar were missing
  from it and the pointer crawled across it, since the compositor gave a CPU-composed output the
  GPU's textures and woke its passes only for the panel's damage; both are fixed in the
  compositor.
- **L3, the calculation.** The bandwidth calculation and deadlines ported, checked on the build
  machine against the trace's values for both the panel's mode and the monitor's, so other monitors
  and modes work. Written on 2026-11-17: amdgpu's calculation vendored unchanged and driven for the
  panel and the monitor together, its results matching both captures' registers on the build
  machine, and pipe 1 lit at any HDMI mode it supports, with the deadlines of each layout for its
  `Presenter` ([Working out a schedule](../drivers/amdgpu/README.md#working-out-a-schedule)). Not
  yet run on the laptop; a mode other than the Dell's is the thing to try.
- **L4, unplugging.** Turning the output off on unplug and lighting it again on plug, end to end
  with the compositor's leave and arrive rules; written with L2.
- **L5, the GPU path.** Flips, the cursor and blanking on the second pipe; the compositor composing
  on the GPU with two outputs; direct scanout on either. Written on 2026-11-17: a `Presenter` per
  pipe in the AMD driver, with pipe 1's flip interrupt, cursor and blanking, `GpuResource.present`
  naming its output, a Vulkan display per output, and a `GpuBackend` per output on one
  `GpuDevice` in the compositor. Run on the laptop on 2026-11-17: the monitor composed on the
  GPU, its tiled frames flipped by pipe 1's interrupt with no underflow, once the first pipe's
  flip interrupt was cleared before it was enabled.
- **L6, sleeping.** Suspend and resume with the monitor lit, setting its mode again from the
  stored configuration (written with L2), and the lid closed with the monitor lit.
- **L7, starting with the lid closed.** Firmware lights the monitor on the first pipe and leaves
  the panel dark. The panel's EDID read over AUX, then the panel lit on the first pipe in its
  EDID's mode in the monitor's place, and the monitor lit on pipe 1; run on the laptop on
  2026-11-17 ([Starting with the lid closed](../drivers/amdgpu/README.md#starting-with-the-lid-closed)).
  Waking now lights the panel the same way, from its mode, rather than writing back what firmware
  set for the pipe; written on 2026-11-17 and not yet run on the laptop.
- **Later.** HDMI audio (the GPU's HDA function and the encoder's audio endpoint), and DisplayPort
  over USB-C, which reuses the panel's link training but needs the port's alternate mode entered.

## Order

| Step | Where it is tested | Needs |
|---|---|---|
| 1. `Display` and `Output`; FirmwareFb, AmdGpu (the panel), VirtioGpu with several outputs and EDIDs (done 2026-11-16; the panel's output seen working on the laptop) | QEMU, laptop for the panel | |
| 2. The compositor split into a desktop and an `Output`, behavior unchanged (done 2026-11-16, with every lit output composed and the others showing the desktop) | QEMU | 1 |
| L0. The Linux capture (taken 2026-11-16) | Laptop, by hand | |
| L1. Detection and EDID on the laptop | Laptop | 1 |
| 3. Several outputs: arrangement, workspaces per output, pointer and keys across outputs (done 2026-11-16, with outputs placed in the order they were lit until step 5's settings) | QEMU, host tests | 2 |
| 4. Displays coming and going, per-set records, the lid (done 2026-11-16; the lid not yet tried on the laptop) | QEMU, host tests | 3 |
| 5. Scale per output and per-display settings (done 2026-11-16) | QEMU | 3 |
| 6. A panel per output (done 2026-11-16), workspace buttons between panels and Settings' Display page (done 2026-11-17) | QEMU | 3 |
| L2-L4. Lighting (L2 lit the Dell on 2026-11-17), the calculation (written 2026-11-17), unplugging | Laptop, host tests | L0, L1, 4 |
| L5-L6. The GPU path (run on the laptop 2026-11-17) and sleeping | Laptop | L4 |

## Decisions

Made on 2026-11-16, and written into the sections above:

- Workspaces per output, with global numbering.
- Super+N for a workspace on another output does not move the pointer.
- With the lid closed and another display lit, the machine runs as with the lid open, on battery
  or AC; sleeping when idle still applies.
- Every panel carries the clock and the status area.
- A display's default scale comes from its EDID's physical size where it gives one.
- Mirroring waits.
- The first monitor on the HDMI port is 2560x1440 at 60 Hz.
