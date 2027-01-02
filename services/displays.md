# Multiple displays

The system drives several displays at once: on the laptop, its built-in panel and a monitor on its
HDMI port; under QEMU, the virtio GPU's outputs. Displays come and go while it runs. This is the
overview: the model, the protocol between the compositor and the display drivers, and where each
part is described in full. The compositor's rules are in [windows.md](windows.md), the protocol in
[display.capnp](../drivers/display.capnp), and how the laptop's display engine lights each display
in [the AMD driver's README](../drivers/amdgpu/README.md).

## The model

- **Each workspace is on one output, and each output in use shows one of its workspaces.** A
  workspace keeps its tree of stacks, its floating windows and where applications go back to
  wherever it is shown; nothing is reflowed or merged. A workspace spanning every output would
  change a reference monitor at every switch and leave a display's part of the arrangement to be
  merged into the rest when it goes. See [Workspaces](windows.md#workspaces).
- **Workspace numbers count the whole list,** whatever output each is on, so Super+3 reaches the
  same task docked or not. Showing a workspace shown on another output focuses it there, and the
  pointer stays where it is. The keys that move workspaces between outputs, and dropping a
  workspace's button on another output's bar, are in [Workspaces](windows.md#workspaces).
- **A window is on one output,** so it has one scale and one refresh rate, and each output composes
  and paces its windows on its own. Moving a window to an output of another scale reconfigures it
  ([Coordinates and scaling](windows.md#coordinates-and-scaling)).
- **The primary output** is the built-in display while it is in use, and otherwise the first in
  use. The panel's dialogs open there, and a display that goes gives it its workspaces. It follows
  from which displays are in use, and is not a setting.
- **Displays leaving and arriving.** A display away for two seconds gives its workspaces to the
  primary output, so a monitor that drops its hot plug signal in standby changes nothing. The
  compositor keeps a record for each set of displays it has seen, 16 at most: which workspaces each
  display held and showed, and where it sat. Connecting a set again puts them back, so plugging the
  same monitor in again restores the arrangement. See [Workspaces](windows.md#workspaces) and
  [Keeping workspaces](windows.md#keeping-workspaces).
- **The lid.** Closing it with another display in use is the built-in display leaving, and opening
  it the display arriving. The machine goes on as with the lid open, on battery or AC: Power's
  `lidClose` applies only while no other display is in use ([The lid](power.md#the-lid)), and
  sleeping when idle applies as always.
- **A bar on every output,** with that output's workspace buttons and the clock, status area and bar
  items on each ([the shell](../apps/shell/README.md#workspaces)).
- **Where displays sit, their scales and modes** are a person's, set on Settings' Display page
  ([apps/settings/README.md](../apps/settings/README.md#display)): each display's place, touching
  another along an edge, through `Compositor.placeOutput`; its scale and mode in
  `system.display.displays`, by the identity its EDID gives it. A display without a scale of its
  own takes one from its size, or from its pixels where its size is not known
  ([Coordinates and scaling](windows.md#coordinates-and-scaling)).
  What each display is taken to show is what its EDID says, or a standard space chosen for it in
  the same setting ([color.md](color.md#characterizing-a-display)), which also turns on
  [HDR](color.md#hdr-displays) for a display that takes it. The
  brightness, `system.display.brightness`, is the built-in display's.

## The display protocol

[display.capnp](../drivers/display.capnp) is the contract. `Display` is a display engine, one per
`display/N`: `outputs` describes each output (its connector, whether a display is connected, its
EDID, the modes it offers, the mode it is lit at, and whether it is a window on a host), `configure` lights, changes and puts out
outputs all or none, and turns on variable refresh (`OutputMode`'s minimum refresh rate) and HDR
where a mode offers them, `output` gives a channel speaking `Output`, which carries the per-screen calls,
and `accelerator` gives the GPU. `Output.setColor` has an engine that can convert what an output
shows to its display's colors ([color.md](color.md#the-display-engine)). A display taken away puts its output out, and lighting it again is
the caller's. [display/edid.h](../user-include/display/edid.h) reads EDIDs, and its `identity()`
names a display by maker, model and serial number; the compositor adds the connector's name for a
display without a serial number. Each output keeps its framebuffer for the driver's life, since a
pageset cannot be revoked.

- **FirmwareFb** serves one output, lit at firmware's mode.
- **IntelGpu** serves the XPS 13's panel as output 0 at its EDID's preferred mode, which offers
  variable refresh down to the EDID's slowest rate, 30 Hz on that panel
  ([Variable refresh](../drivers/intelgpu/README.md#variable-refresh)), and an output for each USB-C
  port, whose monitor it lights on a pipe of its own ([Monitors](../drivers/intelgpu/README.md#monitors)),
  in [HDR](../drivers/intelgpu/README.md#hdr) where the monitor takes it.
- **VirtioGpu** serves every scanout its device has, with QEMU's EDIDs.
- **AmdGpu** serves the panel as output 0 and an output for each connector besides it, which it
  lights on a pipe of its own ([Lighting a connector](../drivers/amdgpu/README.md#lighting-a-connector)),
  with each display's modes from its EDID, in [HDR](../drivers/amdgpu/README.md#hdr) where the
  display takes it.

- **AppleDcp** serves the panel of a MacBook Pro with an M1 Pro as output 0, which offers variable refresh
  ([A Mac's built-in display](../drivers/README.md#a-macs-built-in-display)), and its HDMI port as output 1
  ([A Mac's HDMI port](../drivers/README.md#a-macs-hdmi-port)), each through a coprocessor of its own.

`GpuResource.present` names the output it shows a blob on. libgpu's `desktop_gpu_display_outputs`
lists the lit outputs of the display a GPU was reached through, and the Mesa display WSI
([wsi_display_desktop.c](../ports/mesa/wsi_display_desktop.c)) offers a `VkDisplayKHR` for each,
named by its connector, which `drawing::VulkanDisplay::open` takes by that name.

## The compositor

`Screen` in [compositor.cpp](compositor/compositor.cpp) holds what the desktop shares (workspaces,
seat, focus, windows) and an `Output` for each output: its channel, framebuffer or swapchain,
`Scene`, pacing (at its own refresh rate, or none with variable refresh; see
[Backends](windows.md#backends)), cursor plane, blanking and wallpaper. An output lit at fixed
refresh whose mode offers variable refresh is given it, unless that is turned off for its display. A
window is in the scene of the output its workspace is on, and that output's passes carry its commits
and answer them. `Workspaces` ([workspaces.h](compositor/workspaces.h)) gives each workspace an
output, keeps one shown on each, and keeps the records of the sets of displays;
`arrangement::arrange` ([arrangement.h](compositor/arrangement.h)) keeps the outputs touching and
apart. Both are tested on the build machine. Every output in use composes on the GPU where the first
does, each with a `GpuBackend` of its own on one shared `GpuDevice`, and on the CPU otherwise
([Backends](windows.md#backends)).

## Testing

`tools/run.py test aarch64 --headless --outputs N` gives QEMU's virtio GPU N outputs with a display
plugged into each. The suite's `useDisplay` lights each output, draws on it and puts it out.
`useOutputs` checks each output's scale, place and modes, a panel opened on the second, and a scale
saved for one display alone; then it has the host take the second output's display away and plug
it back in, and checks the output's workspace goes to the primary output and comes back, shown, in
the place it was put. The rest of the suite assumes one output. `tools/drive.py --outputs N` gives
each output a VNC server; its steps name an output with `head`, and `plug`, `unplug` and `resize`
act on one (`tools/drive.py --help`).

`tools/run.py test aarch64 --headless --mac --hardware --outputs 2 --tests useDisplay,useOutputs` does the
same with [the Mac model's](../tools/macmodel/README.md) HDMI port, and `tools/drive.py --mac` has a
`monitor` step.

What QEMU 11.1.3 does, as those runs found (2026-11-16):

- A size of 0x0 disables an output, and any other size enables it. QEMU passes a size on only when
  it differs from the last one asked for, and the first output starts with none asked for, which
  already reads as 0x0, so `unplug` asks for the present size first.
- An output QEMU shows but the guest has not lit is QEMU's 640x480 "Display output is not active"
  picture, which `screendump`'s `head` argument photographs like any other.
- QEMU passes every EDID as a kilobyte; the driver keeps the blocks the base block counts.
- An absolute pointing device, as QEMU's tablet is, reaches only the first output (`Seat::extend`),
  so `drive.py` clicks only there.

The GPU composition of several outputs runs only on the laptop. There, on 2026-11-16 and 17, with
the panel and a Dell U2515H at 2560x1440 or a Lenovo T32p-20 at 3840x2160 and 60 Hz on the HDMI
port: both composed on the GPU; unplugging and plugging the monitor in, sleeping with it lit,
closing the lid with it in use, and starting with the lid closed each worked; and dragging a
workspace's button from one bar to the other moved the workspace.

## Limitations

- **One monitor on the HP laptop.** The AMD driver lights a connector's display on its second pipe
  only, so one is lit at a time beside the panel, over HDMI or DisplayPort, as on the USB-C port
  ([Limitations](../drivers/amdgpu/README.md#limitations)).
- **The panel has one mode,** firmware's, or its EDID's preferred one after starting with the lid
  closed.
- **An absolute pointing device reaches only the first output.**

Not built: mirroring for a projector, which needs either composing twice or scaling one
composition, and a choice of whose size wins; a window shown on every workspace of its output, such
as a call; a wallpaper per output, and an overview of every output's workspaces to drag between; an
external monitor's brightness through DDC/CI, over the I2C line its EDID is read from. A monitor
that takes sound is an output the volume's popup offers while it is lit, over HDMI on AMD's
graphics ([HDMI audio](../drivers/amdgpu/README.md#hdmi-audio)) and over USB-C on Intel's
([monitors' sound](../drivers/intelaudio/README.md#monitors)); AMD's driver does not carry a
DisplayPort monitor's.
