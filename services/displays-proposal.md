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
and go. Each panel shows only its output's workspaces, with their numbers.

| Keys | Proposed action |
|---|---|
| Super+N | Show workspace N on its output and focus it there |
| Super+Shift+N | Send the focused window to workspace N, wherever it is |
| Super+Ctrl+Left or Right | The previous or next workspace of the focused output |
| Super+Ctrl+D | A new workspace on the focused output |
| Super+Left, Right, Up, Down | As now, and past the edge of an output, the stack across it on the neighboring output |
| Super+Shift+arrow | As now, and past the edge, into the neighboring output's shown workspace |
| Super+Alt+arrow | Move the shown workspace to the output that way (new; [shortcuts.h](compositor/shortcuts.h) gains Alt) |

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
Every panel carries the clock, the status area and the bar items.

### Displays coming and going

A display leaving, whether unplugged, switched off, or the built-in panel's lid closed, takes its
output away. Its workspaces move to the primary output, hidden, in their order, keeping their trees,
and the workspace that was shown there is shown on the primary output only if it held the focused
window. An empty workspace that still has its default name is deleted rather than moved, so a
hotel television does not leave workspaces behind.

The primary output is the built-in panel while it is lit, and otherwise the leftmost output. It is
derived, not a setting, until there is a reason for one.

Some monitors drop hot plug detect when they go to standby. A display that leaves is held for two
seconds before its workspaces move; one that comes back within that time changes nothing.

A display arriving makes a new set of connected displays. Each set is named by the identities of
its displays, and the compositor keeps, for every set it has seen:

- where each display sits;
- which workspaces each display held, in order, and which it showed.

When a known set comes back, its record is applied: workspaces return to their displays and each
shows what it showed. Workspaces made since the record was written stay where they are, and
deleted ones are skipped. For a set not seen before, workspaces on displays still present stay, and
each new display shows a new workspace. The record follows every change while the set is
connected, so it is always the last arrangement, as a workspace is ([windows.md](windows.md#where-windows-go-back-to)).
Nothing prompts, and a few sets are kept (proposed: 16, forgetting the least recently connected).

Closing the lid with another display lit is the panel leaving; opening it is the panel arriving,
with the set's record putting its workspaces back. The machine goes on running as it does with the
lid open, on battery or AC: Power's [`lidClose`](power.md#the-lid) applies only while no other
display is lit, and [sleeping when idle](power.md#sleeping-when-idle) applies as always. Without
another display, closing the lid does what it does now.

### What applications remember

Nothing changes. Where an application goes back to and its float choice are per workspace, and a
workspace carries them to whichever output it is on.

### Settings and state

- `system.display.monitors` (new) holds per-display preferences by identity: scale, and later the
  mode and refresh rate.
- A display without a scale of its own takes one from its EDID's physical size where the EDID gives
  one: its pixels per inch over about 110, the density of a desktop monitor at 100%, rounded to the
  nearest of the scales Settings offers and never below 100%. A 27-inch 2560x1440 monitor
  (109 per inch) comes out at 100%, a 27-inch 3840x2160 one (163) at 150%. Otherwise it takes
  `system.display.scale`, which also stays the built-in panel's scale, since that is what a person
  has set for it.
- QEMU's virtual displays report a size too, about 100 pixels per inch when no host window gives
  one, so a headless run's displays come up at 100% where they are 200% now. Step 5 settles what
  the headless runs and the goldens use.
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

`Display` is one screen now. The proposal splits it in two:

- **`Display`**, the controller, one per display engine (`display/0`): its outputs and their
  state, with a generation to follow changes; `configure` to light, change or turn off outputs
  together, refused as a whole when the engine cannot drive the combination (pipes, clocks or
  memory bandwidth); and `accelerator`, as now.
- **`Output`**, reached through `Display.output(id)`: today's per-screen calls, `mode`, `frame`,
  `flush`, `watch`, `blank`, `showing`, the cursor calls, and `brightness` where the output has a
  backlight.

An output's description gives a stable identifier for its connector, whether it is built in,
whether a display is connected, the display's EDID bytes, the modes it offers, and the mode it is
lit at, if any. Which outputs are lit and at what mode is the compositor's decision, from the
settings, the lid and the per-set records; the driver lights nothing itself beyond what firmware
left lit.

Identity comes from the EDID: the manufacturer and product codes and the serial number, or the
serial string, with the connector added when a display has neither, so two identical monitors
without serials are told apart by where they are plugged in. A shared EDID parser, tested on the
build machine, serves the drivers and the compositor: identity, name, physical size, detailed
timings and standard modes.

An output's framebuffer is a pageset, which cannot be revoked
([the display resize's constraint](../drivers/display.capnp)), so each is allocated once for the
connector's life at the largest mode the driver supports there, and reused when a display is
plugged in again. A disconnected output's calls answer an error rather than write anywhere.

This is a breaking change to the SDK: `libgpu`'s `desktop_gpu_open_display` and
`desktop_gpu_display_mode`, `GpuResource.present` (which then names an output), and the Mesa
display WSI ([wsi_display_desktop.c](../ports/mesa/wsi_display_desktop.c)), which lists one
`VkDisplayKHR` per lit output.

## The compositor

`Screen` holds one display throughout [compositor.cpp](compositor/compositor.cpp). The first step
splits it, with no change in behavior: a desktop-wide part (workspaces, seat, focus, windows) and
an `Output` per display (its channel, framebuffer or swapchain, `Scene`, `Pacing`, cursor plane,
blanking and wallpaper image). Then:

- An arrangement class, tested on the build machine like `Layout` and `Workspaces`, places outputs,
  confines and moves the pointer, and finds neighbors across output edges.
- `Workspaces` assigns each workspace an output and keeps one shown per output; the per-set records
  and the leave and arrive rules are its, also tested on the build machine.
- Each output composes on its own: its damage, passes and present timing, so a 30 Hz monitor
  does not pace the panel's windows.
- `Compositor.outputs` (new) tells the shell and Settings what is lit, its logical size, scale,
  name and identity; `Compositor.workspaces` gains each workspace's output.

On the CPU this is the work. On the laptop's GPU it also needs a swapchain per output, presents
waited on per output, and direct scanout per output. Until that lands, the compositor composes on
the CPU while more than one output is lit, through the fallback it already has.

## Testing under QEMU

QEMU's virtio-gpu takes `max_outputs`, reports each output's size and whether it is enabled, gives
an EDID for each, and raises the configuration change [the driver](../drivers/virtiogpu/virtiogpu.cpp)
already handles for resizing. The driver asks for no EDID yet and shows only the first output. That covers the protocol, the compositor and the
whole model above. What needs confirming first, with QEMU itself:

- a VNC server per output (`-vnc unix:<path>,display=<device>,head=<n>`), so `tools/drive.py` can
  resize each output with SetDesktopSize as it resizes the one now;
- that asking a head for 0x0 disables its output, which is how a test unplugs a display, and any
  size enables it again;
- `screendump`'s `head` argument, for a picture of each output;
- how absolute pointing should map with several outputs. A tablet not bound to a head gives
  positions the guest cannot place on an output, and QEMU can bind a tablet to each head. One
  absolute device spanning every output is the simplest rule for the product, with `drive.py`
  working out positions from the arrangement.

Then:

- `tools/run.py` and `tools/drive.py` take `--outputs N`, and drive steps name a head.
- The test suite checks that the display lists its outputs with EDIDs, lights and turns off a
  second, and flushes to each.
- A suite test asks the host to unplug and replug the second output, as headless runs already plug
  in USB devices over QMP, and checks that its workspace moves to the first output and comes back.
- The arrangement, assignment and per-set rules are host tests; one or two golden images of a
  two-output desktop join `tools/drive`.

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

No path is an HDMI connector, so the HDMI port is one of the DisplayPort paths behind a converter.
For HDMI 1.4b that is most likely a passive level shifter (DP++): the GPU sends TMDS, HDMI's own
signaling, from that UNIPHY and reads the EDID over I2C on the DDC line rather than over AUX, and
amdgpu's display core would handle it as a DisplayPort connector with a dual-mode adaptor
attached. If it is an active converter instead, the GPU sends DisplayPort and the link training the
driver already does for the panel applies. Under Linux the port would show as a `DP-n` connector
either way. Which path, and which signal, is what the first capture below settles.

The display engine has four pipes, of which the driver uses the first, in firmware's mode
([Limitations](../drivers/amdgpu/README.md#limitations)).

### What lighting it takes

Lighting a display firmware did not light is the mode set the driver has never done. Much of it is
what waking the panel already does from nothing ([Waking the display](../drivers/amdgpu/README.md#waking-the-display)):
the video BIOS's tables for the PHY, encoder and pixel clock through the interpreter, the display
clock through the SMU, the pipe's front end, and the stream. What is new:

- hot plug detect for the other pins, polled and then by interrupt;
- I2C on a DDC line, through the display engine's I2C engine or its GPIO pins, for the EDID and the
  dual-mode adaptor's identification, which says whether more than 165 MHz of TMDS clock is
  allowed;
- the mode itself, from the EDID's timings, on a second timing generator and pipe, rather than a
  recorded configuration;
- TMDS rather than DisplayPort through the encoder and transmitter tables, an AVI infoframe, and a
  PLL rather than the DP DTO for the pixel clock;
- display clocks and data fabric minimums for two pipes, and `SetDisplayCount` 2;
- the pipes' delivery deadlines and the shared watermarks, computed for both displays together. The
  panel now keeps firmware's. amdgpu computes them with DCN 1.0's bandwidth calculation and its
  display mode library, MIT-licensed C that can be ported and checked against the trace's values.

### Laptop phases

- **L0, a Linux capture (no code).** [capture-display-linux.sh](../tools/capture-display-linux.sh)
  collects the connectors and EDIDs, the dual-mode adaptor's identification, amdgpu's report of its
  pipes and clocks, `dmesg` with DRM's debugging on, and register traces of amdgpu lighting the
  monitor at probe and of an unplug and replug, once from the console and once under a compositor.
  It says which path and signal the port uses and gives the known-good sequence, deadlines and
  clocks for that monitor's mode.
- **L1, detection.** The driver lists every path, reads each hot plug pin, reads a connected
  display's EDID and adaptor identification, logs them, and logs whether firmware lit any other
  pipe at boot. It reports the monitor as a connected, unlit output. Nothing the panel shows is
  touched.
- **L2, first light.** The first monitor is 2560x1440 at 60 Hz, a 241.5 MHz pixel clock with the
  reduced blanking most such monitors' EDIDs give. That is above the 165 MHz a type 1 dual-mode
  adaptor passes and within HDMI 1.4b's 340 MHz, so L1's adaptor identification has to allow it.
  It is lit at that mode on the second pipe, through the CPU framebuffer and `Output.flush`, with
  the deadlines and clocks the capture recorded, and a suite test shows a pattern on it.
  1920x1080 at 60 Hz (148.5 MHz) is the fallback if the faster clock fails.
- **L3, the calculation.** The bandwidth calculation and deadlines ported, checked on the build
  machine against the trace's values for both the panel's mode and the monitor's, so other monitors
  and modes work.
- **L4, unplugging.** Turning the output off on unplug and lighting it again on plug, end to end
  with the compositor's leave and arrive rules.
- **L5, the GPU path.** Flips, the cursor and blanking on the second pipe; the compositor composing
  on the GPU with two outputs; direct scanout on either.
- **L6, sleeping.** Suspend and resume with the monitor lit, setting its mode again from the stored
  configuration, and the lid closed with the monitor lit.
- **Later.** HDMI audio (the GPU's HDA function and the encoder's audio endpoint), and DisplayPort
  over USB-C, which reuses the panel's link training but needs the port's alternate mode entered.

## Order

| Step | Where it is tested | Needs |
|---|---|---|
| 1. `Display` and `Output`; FirmwareFb, AmdGpu (the panel), VirtioGpu with several outputs and EDIDs; the SDK and ports rebuilt | QEMU, laptop for the panel | |
| 2. The compositor split into a desktop and an `Output`, behavior unchanged | QEMU | 1 |
| L0. The Linux capture | Laptop, by hand | |
| L1. Detection and EDID on the laptop | Laptop | 1 |
| 3. Several outputs: arrangement, workspaces per output, pointer and keys across outputs | QEMU, host tests | 2 |
| 4. Displays coming and going, per-set records, the lid | QEMU, host tests | 3 |
| 5. Scale per output and per-display settings | QEMU | 3 |
| 6. A panel per output, workspace buttons between panels, Settings' displays page | QEMU | 3 |
| L2-L4. Lighting, the calculation, unplugging | Laptop | L0, L1, 4 |
| L5-L6. The GPU path and sleeping | Laptop | L4 |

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
