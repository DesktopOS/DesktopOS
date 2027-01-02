# Color management

Each display is characterized
([Characterizing a display](#characterizing-a-display)); on the laptop and the XPS 13 the display
engine converts what the compositor composes to it ([The display engine](#the-display-engine))
and warms it for the [night light](#night-light); a wide display composes in its own primaries in ten bits; elsewhere
composition converts to the display; a display that takes HDR10 can be lit in it
([HDR displays](#hdr-displays)); the XPS 13's panel shows HDR by raising its backlight
([HDR on the built-in panel](#hdr-on-the-built-in-panel)); and a window may say what its pixels are
([Windows](#windows)), as a Vulkan swapchain does from its color space ([Vulkan](#vulkan)), in
[ten bits](#window-buffers-in-ten-bits) if it chooses, and Chromium and the toolkit's windows draw
in their output's space ([Chromium](#chromium), [the toolkit](#the-window-library-and-the-toolkit)).
[HDR](#hdr) is tone mapped to what the display shows. [Limitations](#limitations) lists what it does
not do.

This covers color management from the file or decoder to the light leaving the display: how a
display is characterized, where content is converted to it, what the display engine does, how
windows say what their pixels are, and what images, video, Vulkan and Chromium do.

## Why it matters on the machines at hand

The laptop's panel, two monitors used with it and the XPS 13's panel differ widely, as their EDIDs
describe them (the Dell's is in [edid_dell.h](../drivers/edid_dell.h), and the others' are from Linux
captures of November 2026):

| Display | Gamut area in CIE xy, against sRGB's | sRGB by default | Bits a component |
|---|---|---|---|
| The laptop's panel | 66% | no | 8 |
| Dell U2515H | 108%; each primary within 0.021 of sRGB's | yes | not given |
| Lenovo T32p-20 | 134%; close to Display P3, a little short of its green | no | 10 |
| The XPS 13's panel | 136%; Display P3's primaries | no | 10 |
| The MacBook Pro's panel | 136%; Display P3's primaries, [says its driver](../drivers/README.md#a-macs-built-in-display) | no | 10 |

Shown as they are, sRGB pictures and the interface look oversaturated on the Lenovo, the XPS 13 and
the MacBook Pro and washed out on the laptop's panel, and only the Dell shows them about right. Conversion makes the
wide ones right; the laptop's panel can only be made right within its gamut, with sRGB's most
saturated colors clipped to its edge. Only the XPS 13's panel describes HDR, in a DisplayID extension
([Limitations](#limitations)).

## The model

- **A color description** says what a buffer's numbers mean: its primaries and white point, and its
  transfer function. Anything undescribed is sRGB, which is what every
  program draws today.
- **A display's characterization** says how the display turns numbers into light: its primaries
  and white, its response, and any calibration curves, from a profile or its EDID (see
  [Characterizing a display](#characterizing-a-display)).
- **Each output has a composition space**, the description the compositor composes that output's
  frame in. It is **standard**, sRGB at 8 bits, or **wide**, the display's own primaries with
  sRGB's transfer function at 10 bits, for a display whose gamut is meaningfully larger than
  sRGB's: one that covers at least 97% of sRGB and whose gamut is at least a tenth larger by area
  in u'v' (`display::color::wide`). The Lenovo, the XPS 13's panel and the MacBook
  Pro's are wide; the Dell and the laptop's panel are not.
- **Content is converted twice at most.**
  1. **Into the composition space**, by the compositor as it draws each window, the wallpaper and
     its own decorations. Skia does this when the images and the surface they are drawn into are
     both tagged, on the CPU and in Graphite's shaders. It is nothing for a window already in the
     composition space, which on a standard output is every window that says nothing.
  2. **From the composition space to the display**, by the display engine as it scans out: the
     display's response, its calibration curves and the night light. On an output whose engine
     cannot, the compositor folds this into the first conversion.
- **Blending stays in the composition space's encoding,** on sRGB-encoded values, as it is today,
  so antialiased text and translucent surfaces look as they do elsewhere. Blending in linear light
  would change both. Text's coverage is
  [corrected for its color](../ports/skia/README.md#coverage) instead.
- **Colors outside the destination's gamut are clipped** (relative colorimetric, each channel
  clamped after the conversion matrix), as Skia and skcms do ([Gamut](#gamut)).

```
decoder / app ──► window buffer, described (sRGB when it says nothing)
                     │  conversion 1: compositor, per window (Skia; Graphite or raster)
                     ▼
               composed frame, in the output's composition space
                     │  conversion 2: display engine, per pipe (or folded into 1)
                     ▼
               link (bit depth, dithering, range) ──► display
```

Keeping the composition space either sRGB or the display's primaries, rather than always a wide
linear space as Windows' FP16 composition does, keeps every frame at 4 bytes a pixel. At 3840x2160
and 60 Hz an FP16 swapchain would double what the display engine reads, on a laptop with one
memory channel ([Working out a schedule](../drivers/amdgpu/README.md#working-out-a-schedule)).

## Displays

### Characterizing a display

The compositor characterizes each display when it is connected, from the first of these that
applies:

1. **A profile the person chose for it,** an ICC file in `/User/Color` or `/Desktop/Color`, named
   in `system.display.displays.<identity>.color`, the per-display settings the scale and mode
   already live in ([displays.md](displays.md)).
2. **A named space the person chose:** sRGB, Display P3 or Adobe RGB, for a monitor set to one of
   those modes on its own menu, which its EDID cannot report.
3. **Automatic, from its EDID:** the chromaticity of its primaries and white (base block bytes 25
   to 34), with these rules:
   - A display that says its default space is sRGB (byte 24, bit 2), or whose primaries are each
     within 0.03 of sRGB's, is sRGB. The Dell is.
   - Primaries that do not make a triangle around the white point, or a white far from daylight,
     are taken as nonsense, and the display as sRGB.
   - Its response is taken as sRGB's transfer function, not the EDID's gamma byte. Nearly every
     EDID says 2.2, and sRGB content has always been shown on such displays as it is, so trusting
     the byte would only lift every picture's shadows. A measured profile's response is used as
     measured.
   - DisplayID data is not read. The XPS 13's panel carries its primaries there too, and they
     agree with its base block's.
4. **sRGB.** Outputs of the virtio GPU are always sRGB, since QEMU's EDID describes a window on
   the host, not a display; so is FirmwareFb's, which has no EDID.

[edid.h](../user-include/display/edid.h) reads an
EDID's colors (`EdidColor`): its chromaticities, gamma, sRGB bit and bits a component, and its
CTA-861 colorimetry, video capability and HDR static metadata blocks.
[color.h](../user-include/display/color.h) holds the rules (`characterize`) and the gamut coverage,
both checked by the `Display color` host test against the three displays' EDIDs. VirtioGpu marks
its outputs `emulated` in [display.capnp](../drivers/display.capnp)'s `OutputInfo`.
`system.display.displays.<identity>.color` takes `automatic`, which is what no choice means, one of
the three named spaces, or a profile's file name or path. The compositor characterizes each output
when it is described and when the setting changes, logs it (`Output 1 (HDMI-A-1) shows sRGB, as
its EDID says it shows by default.`) and reports it in `Compositor.outputs` (`DisplayColor` in
[window.capnp](compositor/window.capnp)), with its coverage of sRGB and Display P3. The `displays`
command prints what each EDID says of color and what it makes of that with no choice. Settings'
Display page offers each display's color in a drop-down, the profiles it finds among them, and says
what the compositor took it to show and its coverage
([Settings](../apps/settings/README.md#display)).

A profile is read with skcms ([profile.cpp](compositor/profile.cpp)), which libskia.so exports for
it (`SKCMS_DLL`, [the Skia port](../ports/skia/README.md)). A matrix and curves profile, which is
what nearly every display profile is, is used as it is. One skcms can use as a destination only by
approximating it, as one built on lookup tables (A2B and B2A) is, is approximated as a matrix and a
single curve, since DCN 1.0 has no 3D lookup table, and the log says so. The display engine takes
the profile's own matrix, and for the regamma a table of 4096 points a channel: the profile's
curves inverted, then its `vcgt` tag's calibration curves, a table or a formula, which skcms does
not read and a parser of ours does. A file that will not read, or will not do, is logged once, and
the display is characterized as without a choice. Only the compositor reads display profiles: a
bare name in `/User/Color`, then `/Desktop/Color`, which hold what a person installed or the system
ships (see [storage.md](storage.md#what-the-user-volume-adds) for what the user volume is trusted
with), and any path given. The `Display profiles` host test checks profiles written by hand. The
system ships none.

There is no calibration tool in the system. A profile is made elsewhere, for instance with a
colorimeter and DisplayCAL under Linux on the same machine, and copied to `/User/Color`. ArgyllCMS,
which such tools are built on, is GPL, which the system does not take.

### The display engine

DCN 1.0 gives each pipe, between its surface and the blending of its planes, a degamma stage, a 3x4
gamut remap matrix, a regamma stage and an output matrix ([Linux's DPP
code](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/amd/display/dc/dpp/dcn10/dcn10_dpp_cm.c);
its capabilities in `dcn10_resource.c`). The output matrix converts to YCbCr where the link carries
[4:2:2](../drivers/amdgpu/README.md#displayport-displays). The second conversion maps onto the
rest, which the driver programs for `Output.setColor` ([Color in the AMD
README](../drivers/amdgpu/README.md#color)):

- **Degamma** decodes the composition space's sRGB encoding to linear light with its ROM curve
  (`CM_DGAM_CONTROL` mode 1). The ROM has a few other standard curves, and a table takes anything
  else.
- **The gamut remap matrix** converts linear light from the composition space's primaries to the
  display's, and carries the night light's white point. On a wide output it is the identity but for
  the night light.
- **Regamma** encodes for the display's response, with its calibration curves applied after. For a
  display taken to respond as sRGB does, which is every display characterized from its EDID, that
  is the regamma's ROM sRGB curve (mode 1). A profile's response and curves take its table: a
  piecewise linear one of 194 points in two RAMs, so a new table is written into the one not in use
  and switched to at the next update.
- **The output pipe** dithers to the bits the link carries (spatial dithering, as Linux sets it), so
  the extra precision these stages carry reaches the screen as dither rather than banding.

The driver programs them under the timing generator's update lock, which it already takes to
change a surface's layout and which Linux takes for a plane's color too, so the stages change
together at a vertical update. The hardware cursor is blended inside the same pipe, and Linux
scales it to the SDR white level for an FP16 plane (`dcn10_set_cursor_sdr_white_level`), which
suggests it passes through these blocks too, so the compositor draws its image in the composition
space ([Composition](#composition)); that it does pass through wants checking on the laptop.

The engine also scans out ARGB2101010, which the wide composition space needs, and FP16. The driver takes ARGB2101010, a present naming it in `<gpu/native.h>`'s
`DESKTOP_GPU_FORMAT_A2R10G10B10`; FP16 it does not take. ARGB2101010 is 4 bytes a pixel like
ARGB8888, so the display reads no more memory for it, and the bandwidth calculation already
assumes a 30-bit line buffer.

For the link:

- **Bit depth.** The AMD display engine sends 8 bits a component, dithered, out of HDR. The laptop's
  panel takes no more, and the Lenovo's 4K at 60 Hz in 10 does not fit HDMI 2.0. In HDR it sends 10
  where the link carries them. The XPS 13's panel is sent 10, and so is a monitor on its USB-C ports
  that takes them, where the link carries them.
- **Range.** RGB is sent at full range and, out of HDR, the AVI InfoFrame leaves the quantization at
  its default. A television may read a CTA video mode's default as limited range and crush the
  blacks.
- **Colorimetry.** SDR RGB needs no signaling. In HDR the link says BT.2020 and PQ.

The XPS 13's display 30 has the same three stages in each pipe, after its planes are blended, so
they convert the cursor too: a pre-CSC LUT of 129 points shared by the three channels, the pipe CSC,
a 3x3 matrix with offsets after it, and a post-CSC LUT of 510 points a channel spaced by powers of
two, or for a table alone of 1024 ten-bit points. There are no ROM curves, so the driver works
sRGB's into the LUTs. The LUTs and the CSC are double-buffered and change together at the frame
after the driver arms them ([The pipe's color in the Intel
README](../drivers/intelgpu/README.md#the-pipes-color)).

VirtioGpu and FirmwareFb have no such engine, nor has the Intel driver while it keeps firmware's
lighting.

### The display protocol

[display.capnp](../drivers/display.capnp) has:

- `OutputInfo.colorTransform`: whether the output's engine converts.
- `Output.setColor` with a `ColorTransform`: a degamma curve, a 3x4 matrix and a regamma curve, as
  KMS's `DEGAMMA_LUT`, `CTM` and `GAMMA_LUT` are. Each curve is the identity or sRGB's. The
  transform is shown from the next vertical update and lasts across blanking, putting the output
  out and sleeping. Drivers without an engine answer `kNoCall`. With `withPicture` it is held until
  the next picture and shown in the same update, which the Intel driver does ([The pipe's color in
  the Intel README](../drivers/intelgpu/README.md#the-pipes-color)) and the AMD driver answers with
  `kInvalid`.
- `Output.brightness`'s `dimmest`: how much light level 0 gives, as a share of the brightest, for a
  panel whose light rises evenly with the level. The Intel driver answers the least duty cycle of the
  backlight's, which the VBT gives, and the AMD driver zero, for unknown.

A curve may also be a table, per channel, which the AMD driver takes for the regamma alone and
turns into its RAM's form, and the Intel driver samples into its LUTs, for the degamma only where
its channels agree. Two more are for [HDR displays](#hdr-displays): a degamma that carries sRGB's
curve on past white, and a regamma of PQ. `Display.configure` takes a
transform with a mode, which is shown from the mode's first frame. `GpuResource.present` in
[gpu.capnp](../drivers/gpu.capnp) takes A2R10G10B10 where the display composes wide, and VirtioGpu
refuses any format but its two. `OutputInfo` does not list the formats an output scans out: the
displays that have an engine are AMD's and Intel's, which both take ten bits.

Describing the transform as these three stages, rather than as profiles, keeps profile parsing out
of drivers and keeps the protocol to what display engines have in common.

### HDR displays

A display that takes HDR10 can be lit in it, which gives HDR windows the brightness the display has
past an ordinary window's white and leaves everything else looking as it does. It is off until a
person turns it on for that display (`system.display.displays.<identity>.hdr`, the HDR checkbox on
Settings' Display page), since a monitor in its HDR mode often ignores its own brightness and color
controls, and a television changes picture mode.

A mode offers HDR (`OutputMode.hdr`) where the display says it takes PQ and BT.2020 RGB, the link
carries it, and the driver sends it, which the AMD driver does for the displays on its connectors
([HDR in the AMD README](../drivers/amdgpu/README.md#hdr)) and the Intel driver for those on USB-C
([HDR in the Intel README](../drivers/intelgpu/README.md#hdr)). The display is told what
to expect once, in metadata that does not follow what is shown: its own primaries and its own peak,
so it has nothing left to tone map. The compositor and the driver take both from the EDID by the
same rule (`display::color::hdrOf`): the primaries where they are wide and otherwise Display P3's,
since a television's EDID may give BT.709's whatever it shows, and the peak, or 1000 cd/m² where it
gives none.

**Ordinary white** is shown at 203 cd/m², BT.2408's reference white, or the
`system.display.displays.<identity>.hdrWhite` a person chose, from 80 to 480 cd/m², which Settings
calls the SDR brightness. The peak over the white is the output's *headroom*, about 5 at 203 of
1000.

**Composition** stays in sRGB's encoding, at four bytes a pixel. The output composes in the
primaries it is sent, on sRGB's curve carried on past one to the headroom, all divided by one number
so that the brightest is one (`description::hdrSpaceOf`). Ordinary colors are then what they are on
another output divided by that number, so antialiased text, shadows and translucent surfaces blend to
the same colors as elsewhere. At a headroom of 5 ordinary white is at about half of the range, so an
ordinary window has some 500 of the ten bits' levels, twice an eight-bit output's. PQ's own curve
would divide its levels better but blend differently, and half floats would double what is composed
and read.

**The display engine** takes the rest: the degamma decodes that curve, the matrix converts the
primaries to BT.2020's with the night light's gains before it, and the regamma encodes PQ, one being
the peak. The hardware cursor is drawn in the composition space and converted with the rest.

**HDR windows** are tone mapped to the headroom rather than to white, by the same curve as [HDR
elsewhere](#hdr), so what is within the display's range is shown as it was mastered, and only what is
brighter than the display is rolled off. Screenshots are in ordinary range whatever the output's: `Scene::paintStill` draws
through the tone map an SDR output uses, in the preferred space, which is the output's primaries with
sRGB's curve.

**Going in and out of HDR** lights the output again. A frame composed for one is far too bright or
dark in the other, so none may be shown there: `Screen::light` stops drawing the output, clears its
framebuffer to black, which is the same in both, gives `configure` the transform with the mode, and
draws again once it answers. A display that will not light in HDR is lit without it, and is tried
again when it is plugged in again or the displays' settings change. Changing the white while HDR is
on needs none of that: the engine is given another transform and the swapchain's images are drawn in
another space (`VulkanDisplay::setSpace`).

A color chosen for the display ([Characterizing a display](#characterizing-a-display)) is not used in
HDR, where the display converts from BT.2020 to its own colors itself.
`Compositor.outputs` reports whether a display offers HDR at its mode, whether it is on, the white and
the peak, and `displays` which modes offer it. `hdrpattern`
([hdrpattern.cpp](../apps/displays/hdrpattern.cpp)) shows grays of known light, every light up to a
peak, and the primaries of three spaces, in a window described as HDR.

### HDR on the built-in panel

The XPS 13's panel is an ordinary LCD whose backlight usually has brightness to spare. While an HDR
window is visible on it, the compositor raises the backlight and has the display engine darken the
picture by the same factor, so ordinary windows look as they did and the HDR one may be that much
brighter than white. Nothing else changes, so unlike a monitor's HDR it is on unless
`system.display.displays.<identity>.hdr` is off, and while no HDR window is visible the panel is
composed and lit as without it.

`PanelHeadroom` ([headroom.h](compositor/headroom.h)) decides how far the backlight has risen, and
`Screen::moveHeadroom` carries it out:

- **How much is offered** is the panel's brightest over the light white has at the brightness set, by
  `dimmest`: on mains at most 4.9 times white, what a film graded to 1000 cd/m² needs, and on battery
  at most 2, since a raised backlight lights the whole panel. It is offered in steps of an eighth, and
  below 1.25 not at all, so from about 90% brightness up HDR is tone mapped to white [as on an
  ordinary display](#hdr). Windows are told the headroom offered, whether or not the backlight has risen.
- **Composition** changes first: to the panel's own primaries on the extended curve of an [HDR
  display](#hdr-displays), its range always 4.9 times white so that brightness changes do not change
  it, and with it the engine's conversion, `withPicture`, so that no frame is shown through the wrong
  one. White is still white, at about half of the ten bits' range.
- **The backlight** then rises, at most threefold a second in steps of 1/120 s, each with the engine
  given the table for that step. The two are separate calls that need not reach the same frame, and a
  step is about 1% of the light. HDR windows are tone mapped to what the backlight gives at each step,
  so they brighten as it rises.
- **The conversion** is one regamma table of 1024 points a channel, one for each value of the ten
  bits, with the degamma and the matrix bypassed: the panel composes in its own primaries, so its
  channels do not mix, and a point for each value loses nothing in dark shades. The table carries the
  night light's gains and a profile's curves (`panelTable`). What is brighter than the backlight gives
  is held at its brightest.
- **It falls** again 3 s after the last HDR window has gone or been covered, at the same rate, and then
  the output composes in ordinary range again.

A change of brightness eases white [over 100 ms](windows.md#brightness) and moves the backlight's
rise with it. Brightness as a
person, Settings and `Compositor.brightness` see it stays the one set.

It takes a built-in panel composed on the GPU in ten bits in its own primaries, a display engine, and
a backlight that reports `dimmest`, which the XPS 13 has; the laptop's panel is neither wide nor
reports it. `Compositor.outputs` reports its HDR as offered and on with a white and peak of zero.
The `panel headroom` host test checks the offers, the ramp, and that ordinary colors come out of the
table and the backlight within a level of what they were.

### Night light

`system.display.nightLight` is off, `sunset` (from sunset to sunrise) or `hours`
(from `nightFrom` to `nightTo`, local times as HH:MM), and `nightTemperature` the color temperature
white is shown at meanwhile, from 1900 to 6500 K, 3400 by default. Sunset is reckoned with NOAA's
solar equations from the coordinates `zone1970.tab` gives the place that names `system.time`'s zone
([time zones](time.md)), so no location service is needed; a zone it does not name, such as UTC,
follows the hours instead. [night.h](compositor/night.h) holds the schedule and
[color.h](../user-include/display/color.h) the warmth, both checked by the `Night light` host test.

The compositor, which already owns each output's brightness, takes a black body's chromaticity at
the temperature (Kim et al.'s fit to the Planckian locus) and finds what each of the display's
linear red, green and blue must be multiplied by to reach it, relative to 6500 K so that changes
nothing, the largest one: the light is made warmer by taking away, never by adding. Those gains
go into the matrix the display engine is given, so the night light costs nothing a
frame, covers any buffer shown as it is, and needs no redraw. A change eases over four seconds in
ten even steps of mireds. Between changes one timer waits for the next sunrise, sunset or hour, at
most half an hour. That timer counts no time the machine sleeps, so the firmware's `resumed` event
has the compositor work it out again on waking; the half-hour limit covers a machine that does not
report waking. With the night light off no timer runs. The log says `The night light is on, white at 3400 K.` and `The night light is off.`

An output without an engine, as under QEMU, is warmed by composing in a warmed space instead
([Composition](#composition)), which converts every window while the night light is on and redraws
the screen at each step.

## Composition

The compositor owns each output's color, as it owns the output's mode, scale and brightness. From
the characterization it chooses the composition space and works out the engine's transform, and
reports the characterization, with its source and the display's gamut coverage, through
`Compositor.outputs` for Settings.

An output whose engine converts composes in sRGB, the standard space,
or, for a wide display, in the display's own primaries with sRGB's curve, its swapchain in ten bits
where the display offers them (`Screen::compositionSpaceOf`). Its engine is given the conversion
from that space to the display (`Screen::convertColor`): from sRGB to its display's primaries, or
the identity for a wide one, warmed by the night light, or none at all for a display taken as sRGB
with the night light off; when it is opened and whenever its characterization changes. A change
between standard and wide opens the output's swapchain again, as a new mode does. The log says
each, as `Output 1 (HDMI-A-1) composes on the GPU, in its display's own primaries in ten bits.` and
`Output 1's display engine converts its own primaries to its display:` with the matrix. An output
without an engine, as a Mac's, composes into a surface or swapchain tagged with the display's own space, its
primaries or profile's matrix with sRGB's curve, warmed by the night light (`Screen::compositionSpaceOf`, `description::displaySpaceOf`), so Skia converts every
draw to it; a display taken as sRGB with the night light off is tagged sRGB, which converts nothing
that says nothing. A change of that space redraws the output. The GPU swapchain and workspace
snapshots are tagged with the composition space. Each window's buffers are drawn as being in the
space its description names (`WindowService::sceneBuffer`), kept with each buffer so a raster buffer
is not uploaded again at every commit; a window that says nothing is drawn as it was. A texture's
image shares the texture (`SkImage::reinterpretColorSpace`); a raster buffer's reads the client's
pages in place (`drawing::reinterpretInPlace`), since `reinterpretColorSpace` copies a raster
image's pixels and the copy would go on showing the buffer as it was first drawn.
The wallpaper is decoded into sRGB from its profile. Each window is told what its output prefers
(`WindowService::compose`): the space it composes in, unwarmed, where that is the display's own,
and sRGB otherwise; a window drawing in the preferred space follows it. `Compositor.outputs`
reports the characterization but not the composition space or the transform. Checked under QEMU on
2026-11-19 with `drive.py`: the night light warmed the screen, a caption's (33, 59, 125) becoming
(33, 44, 63); choosing Display P3 for the virtual display made it (39, 58, 121), sRGB's colors as
Display P3 numbers; and the golden images were unchanged with neither.

- **Tagging.** The swapchain's images and the CPU path's raster surface are tagged with the
  composition space, and each window's image with its description, so Skia converts as it draws.
  Frames, captions, shadows and the desktop color are drawn from sRGB colors, which Skia converts
  the same way. Workspace snapshots and translucent group surfaces are in the composition space,
  and so is the image a display's own cursor plane shows (`Scene::cursorImage`), drawn again when
  that space changes: an engine converts it with the plane it is blended into, and a display
  without one, as virtio-gpu's, shows it as the output composed it, warmed by the night light
  where composition is. The scene's host tests check that a cursor's sRGB red is converted for a
  Display P3 output.
- **The wallpaper** is decoded with the profile it carries, into the composition space, and
  decoded again when that changes.
- **A wide output** composes into an A2R10G10B10 swapchain, the same size as an 8-bit one, and
  converts every window that does not draw in its space: decoding sRGB, a matrix, encoding again,
  per pixel. That is arithmetic in a pass whose cost is mostly memory traffic.
- **On the CPU path,** which QEMU, UTM and FirmwareFb use, and a Mac whose GPU did not start, the
  raster surface is tagged with the display's characterization itself, so the first conversion does
  the second's work too, without calibration curves, which need per-channel tables. With the defaults
  every output there but the Mac's panel is sRGB, so this costs nothing unless a person chooses
  another characterization.
- **Showing a buffer as it is** ([windows.md](windows.md#showing-a-buffer-as-it-is)) takes only a
  buffer in the composition space, so on a wide output only a window drawing in the preferred space,
  in eight bits or ten.
- **Screenshots** ([windows.md](windows.md#screenshots)) are drawn in the space the output prefers
  and say which it is.

## Windows

### Describing a window's pixels

[window.capnp](compositor/window.capnp) has a `ColorDescription`:

- **Primaries:** sRGB (which BT.709 shares), Display P3, Adobe RGB, BT.2020, a white point and
  three primaries as chromaticities, or those the window's output prefers.
- **Transfer:** sRGB's, linear, gamma 2.2, BT.1886, the seven parameters skcms describes curves
  with, or, for [HDR](#hdr), PQ or HLG with the content's reference white and peak in cd/m², or
  sRGB's curve carried on to a headroom, which its one stands for.
- **Preferred:** what the window's configuration prefers, its output's primaries with sRGB's curve,
  on the output the window is drawn on. A program that renders into the display's space, as
  Chromium can, says this rather than spelling out a display's primaries, and its buffer then
  qualifies to be shown as it is.

On an output lit in HDR, the preferred primaries on the extended curve at the output's headroom are
what it [composes](#hdr-displays) in, so a window with HDR content that draws in them, as Chromium's
do, is not converted, and its buffer too can be shown as it is.

`Window.setColor` sets the description the next commit applies, as Wayland's color management
protocol does, and a window starts as sRGB. `configure` carries the preferred description with
the size and scale: the display's primaries, by name or as chromaticities, with sRGB's curve, on an
output composing in them, and sRGB otherwise; and the output's headroom, one unless it is lit in
HDR or is a [panel whose backlight can rise](#hdr-on-the-built-in-panel). They change with a new
generation, as when the window moves to another output or the person
chooses another profile, SDR brightness or panel brightness, and a window that described its pixels in the preferred
primaries is drawn in the new ones.

Descriptions are parametric only. A program with an ICC profile converts with skcms in its own
process, or finds a parametric description that matches, so the compositor never parses a
profile a program gave it. Chromium and Skia both convert this way already. The compositor checks
a description's numbers ([description.h](compositor/description.h), the `Window color descriptions`
host test): finite, primaries that could be a display's (`display::color::plausible`), a curve
skcms takes as sRGB-like and can invert, luminances of 1 to 10000 cd/m², and a headroom of 1 to 125;
otherwise `kInvalid`.
The suite's window test checks that.

### HDR

A window brighter than its white, one whose pixels are PQ's, HLG's or on the extended curve, is shown
within the range of its display: its reference white is the display's white, as an ordinary window's is, and what is brighter is rolled off to fit. On an
output lit in HDR the display's range goes past its white, to the output's
[headroom](#hdr-displays), and on the [built-in panel](#hdr-on-the-built-in-panel) to what its
backlight gives at the time. The white is 203 cd/m² and the peak 1000 where the description does not say, BT.2408's
white and what most content is mastered to.

Skia converts both curves, and HLG with the system gamma BT.2100 gives a display of the
description's peak, into linear light whose one is the reference white. The scene draws the
window's image through a color filter, [`drawing::toneMap`](../user-include/drawing/tone.h), which
brings what is past the display's brightest back within it before Skia converts it to the composition
space. The curve is the EETF of ITU-R BT.2390: dark and middle tones keep their light, and above a
knee a spline carries the peak to the brightest. On an ordinary display, for a peak of 1000 cd/m² the
knee is near 90, and the reference white is shown at 79% of the display's light, which is what leaves
room for highlights. The curve is worked out from the largest of a color's linear BT.2020 components
and scales the three alike, so a color keeps its hue. A peak no brighter than the display's is only
converted.

A window on the extended curve has ordinary colors beside its brighter ones, as Chromium's have the
page around a film, so everything up to white keeps its light and only what is past it is rolled off
(`keepsWhite`). The page then looks the same in a screenshot, on a display with less range than the
window was drawn for, and while the built-in panel's backlight is still rising.

Viewer describes a film's surface so, with the curve, primaries and peak its container or stream
gives ([media](../library/media/README.md#what-a-pictures-colors-are)), and converts the film's
first picture and thumbnail to sRGB itself.

The same filter draws on the GPU, on the CPU and into workspace snapshots and screenshots, and any
program can draw an HDR picture through it. On the CPU it takes about 200 ms for a 1920x1080
picture, so there a buffer of video samples, which is made into pixels at each commit anyway, is
converted in them by a table of 33 colors a side
([`drawing::Cube`](../user-include/drawing/cube.h)), drawn once through the same filter and
interpolated between; that takes about 14 ms, and does the conversion of films in BT.2020 without
HDR as well. Both were measured on the build machine, one thread, on 2026-12-24. Grays come out
within a level of what the filter draws, and saturated colors at the edge of the output's gamut
several levels out.

The `tone mapping` and `Window color descriptions` host tests check the curve and the table, and the
scene's that windows and embedded surfaces are drawn through it. The suite's Graphite test checks
that a GPU draws as the CPU does, and its previews test shows a film in PQ.

### Window buffers in ten bits

A buffer drawn on the GPU may be `xrgb2101010` ([window.capnp](compositor/window.capnp)'s
`PixelFormat`): opaque, ten bits a component, red highest after two unused bits, which
`Window.attach` takes and `Window.acquire` refuses with `kInvalid`. It is four bytes a pixel like
`xrgb8888`, so it costs no more memory, and the display reads no more to show it. The compositor
samples it as `A2R10G10B10_UNORM_PACK32` with alpha forced to one (`VulkanContext::importImage`)
and converts it from its description as any window, and a buffer the display could show as it is
([Composition](#composition)) is presented as ARGB2101010, whether the output composes in eight
bits or ten. Mesa's window surface makes a swapchain in `A2R10G10B10_UNORM_PACK32` one
([Vulkan](#vulkan)). The suite's window test checks that `attach` takes the format and `acquire`
refuses it, with a stand-in for the GPU's buffers.

What it leaves out, and why:

- **Buffers in pages.** Skia's 8-bit raster pipeline has no stages for 1010102 (only the float
  pipeline loads and stores it, in
  [SkRasterPipeline_opts.h](../external/skia/src/opts/SkRasterPipeline_opts.h)), so everything a
  program drew into one on the CPU, text and fills included, would run the slower float pipeline,
  as would the CPU path's composition of it. Toolkit and other CPU-drawn windows stay in eight
  bits; the interface's colors need no more.
- **Translucency.** Two bits of alpha blend in four steps, which would band a shadow or an
  antialiased edge, so there is no `argb2101010`, and Mesa refuses a 10-bit swapchain with
  premultiplied composite alpha. A wide translucent window would need half floats.
- **Linear light without banding.** Ten bits linear steps by 1/1023 above black, about three
  times sRGB's first 8-bit step (1/255/12.92), so a linear swapchain's dark gradients band less
  than in eight bits but more than sRGB's. Matching sRGB near black takes 12 to 13 bits, which is
  why linear composition elsewhere is in half floats: eight bytes a pixel, which no window buffer
  is and the AMD driver does not scan out.

Where the link carries eight bits, as the panel's and the Lenovo's 4K at 60 Hz over HDMI 2.0 do,
the extra bits reach the screen as the output pipe's dither ([The display
engine](#the-display-engine)).

### The window library and the toolkit

`Window::setColor` takes a standard space or the preferred one, or a standard space's primaries with
PQ's or HLG's curve and the content's luminances. A toolkit window, as Settings',
Files' and the file dialogs' are, describes its pixels as the preferred description and draws in
it, eight bits a component since it draws on the CPU
([Window buffers in ten bits](#window-buffers-in-ten-bits)): the window host tags each frame's
surface with the configuration's `colorPrimaries` and sRGB's curve, so Skia converts the
interface's colors, which are chosen in sRGB ([style.md](../library/ui/style.md)), and every
picture from the space it says it is in, an untagged one from sRGB, and the compositor shows the
window without converting it. A change of space, as when the window moves to another output, redraws
it whole. Where every output composes in sRGB, as under QEMU, nothing changes: the golden images
are the same. Overlay popups, tooltips and drag images stay sRGB and are converted by the
compositor ([the toolkit](../library/ui/README.md#drawing-and-shutdown)).

The Previewer decodes a picture or animation into the primaries its client asks for, which the
toolkit takes from the window showing the preview, so a Display P3 photograph keeps its gamut on the
Lenovo; the pixels [preview.capnp](../apps/previewer/preview.capnp) carries say what they are in, and
the toolkit tags its image with that. Fonts' specimens, SVGs, documents' pages and covers stay sRGB.
A preview decoded on one output and shown after the window moves to another is converted as it is
drawn, keeping no more of its gamut than the first output's space held. The suite's preview test
checks that sRGB red decodes to Display P3's numbers when asked.

### Vulkan

The Mesa window surface ([wsi_window_desktop.c](../ports/mesa/wsi_window_desktop.c))
offers, where an application enables `VK_EXT_swapchain_colorspace` (which RADV advertises), `DISPLAY_P3_NONLINEAR`,
`DISPLAY_P3_LINEAR`, `BT709_NONLINEAR`, `BT709_LINEAR`, `ADOBERGB_NONLINEAR` and
`PASS_THROUGH_EXT`, as well as the HDR ones below; without it, only
`SRGB_NONLINEAR`, as Vulkan requires. A swapchain sets the window's description from its color
space before its first commit through `<window/surface.h>`'s `desktop_window_surface_set_color`,
BT.709's curve and Adobe RGB's gamma as skcms's parameters. One in `PASS_THROUGH_EXT` sets none: the
application describes the window itself, by the same call on a connection of its own, before the
swapchain's first present, and once another swapchain's presents are over, which destroying it waits
for. A ten-bit one may also be in
`HDR10_ST2084_EXT` or `HDR10_HLG_EXT`, whatever the display, since the compositor fits [HDR](#hdr) to
it; the peak is `vkSetHdrMetadataEXT`'s `maxContentLightLevel`, or its `maxLuminance` where that is
zero, applied with the next present. Window surfaces offer
`A2R10G10B10_UNORM_PACK32` beside the `B8G8R8A8` formats, in every color space, and attach its
images as `xrgb2101010` ([Window buffers in ten bits](#window-buffers-in-ten-bits)), opaque only; a
linear space still bands in its darkest steps.

### Chromium

In [DesktopOS-Ports](https://github.com/desktopos/DesktopOS-Ports/blob/master/chromium/README.md) (patches 0086 and 0117), the Ozone platform takes each window's display color spaces from its configuration's preferred
description and headroom (the window library's `Configuration::colorPrimaries` and `headroom`), which
reach it with each configuration as the scale does, and gives its one screen's display the last window's. Chromium
then draws web content, pictures with their profiles, CSS's wide colors and video into that space,
converting video's primaries and transfer as it already does and its YCbCr matrix in the sampler.
A window Viz composites on the GPU presents through ANGLE's EGL window surface, whose swapchain is
in `PASS_THROUGH_EXT`, and the platform gives the window the preferred description. Where Viz
composites in software, Chromium rasterizes in sRGB whatever the display's space, and its commits are
sRGB. The depth is 8 bits a component, since its tiles are 8-bit and ten bits would gain little but
video's conversion.

On an output lit in [HDR](#hdr-displays), pages see a display that shows HDR (CSS's
`dynamic-range: high`), and while a window has HDR content on it, a film, a picture with a gain map
or a canvas brighter than white, Viz draws the whole window in what the output composes in, the
preferred primaries on the extended curve at its headroom, in ten bits. The compositor then converts
nothing, ordinary content keeps its colors, and Viz blends in that space directly, without the
half-float layer it needs for a window in PQ. Viz tone maps the content to the headroom itself, taking
203 cd/m² as white, and to an ordinary display's range elsewhere. The EGL surface is made again as HDR
content comes and goes and as the headroom changes.

On the [built-in panel](#hdr-on-the-built-in-panel) pages see the same wherever its brightness leaves
room, and the backlight rises while a window has HDR content on it. The output's range is then more
than the window's headroom, so the compositor converts the window, its ordinary content still exact.

Programs that describe nothing, as the ported games and the Terminal do, stay sRGB and are
converted by the compositor wherever the composition space is wide.

## Images

- **Decoding.** Skia's decoders read the profiles PNG (`iCCP`, `sRGB`, or `gAMA` with `cHRM`),
  JPEG (APP2) and WebP carry; GIF has none and is sRGB. Pictures are decoded in the process that
  shows them, the Previewer's restricted helper above all, with skcms converting.
- **AVIF.** An AVIF file carries an ICC profile, or else its primaries and transfer function
  (CICP). Upstream's AVIF decoder reads the profile, and of CICP only the PQ and HLG transfer
  functions. A Skia patch ([ports/skia](../ports/skia/README.md#patches)) also takes the CICP
  primaries (BT.709, BT.2020, Display P3) with an SDR transfer function Skia describes exactly, so a
  phone's Display P3 photograph keeps its colors.
- **Gaps in the decoders.** The PNG decoder, over libpng, does not read `cICP`. A JPEG that marks
  Adobe RGB only in its EXIF interoperability index is read as sRGB.
- **Writing.** The Shell saves screenshots as PNG with Skia's encoder, which embeds the picture's
  space as an ICC profile, or as an `sRGB` chunk for sRGB (built;
  [screenshots](../apps/shell/README.md#screenshots)). It writes no `cICP`.
- **Thumbnails** that [Files](../apps/files/README.md#thumbnails) keeps are sRGB.

## Gamut

Clipping keeps colors within the destination's gamut exact and moves those outside to its edge, a
channel at a time, which can shift a saturated hue and flatten detail in it. That is the usual
choice for an SDR desktop. It shows most where a window is much wider than its output, as a Display
P3 photograph is on the laptop's panel.

Each display's coverage of sRGB and of Display P3, the overlap of their gamut triangles in CIE
1976 u'v', is reported with its characterization, so Settings can say what a display can show.

## Settings and tools

- `system.display.displays.<identity>.color`: automatic, sRGB, Display P3, Adobe RGB, or a
  profile's path.
- `system.display.displays.<identity>.hdr` and `hdrWhite`: whether the display is lit in
  [HDR](#hdr-displays) where it offers it, and the light of ordinary white in it; for the [built-in
  panel](#hdr-on-the-built-in-panel), `hdr` is whether its backlight rises for HDR.
- `system.display.nightLight`, `nightFrom`, `nightTo` and `nightTemperature`: the night light.
- Settings' Display page has a color choice for each display, Automatic, the standard spaces and
  the profiles in `/User/Color` and `/Desktop/Color`, with what the compositor took it to show; HDR
  and the SDR brightness for a display that offers it; and the night light's schedule and warmth.
- The `displays` command prints what each display's EDID says of color, and what the display is
  taken to show with no color chosen for it, where that came from and its coverage.

## Testing

- **On the build machine:** the EDID's color fields, from the Dell's EDID and the chromaticity
  bytes of the panel's and the Lenovo's; the characterization rules; the matrices against skcms;
  the night light's matrix, which must be the identity at 6500 K; DCN's encodings of the matrix and
  of a regamma table; `vcgt` parsing; and Scene tests drawing described windows onto a CPU canvas of
  each composition space. For HDR displays: which EDIDs take HDR; PQ and the composition space's
  curve, there and as the display engine's tables hold them; the InfoFrames and packets; and that
  ordinary and HDR windows come to the light they should in the composition space.
- **Under QEMU:** `setColor`'s checks and `configure`'s description; a characterization chosen for
  a virtio output, exercising the CPU path's conversions. Every virtio output being sRGB keeps the
  golden images as they are.
- **On the laptop:** by eye, the Lenovo in its own sRGB mode against the system's conversion with
  the automatic characterization; the night light, which should warm the white pointer with the
  rest of the screen if the cursor passes through the color blocks, and leave it stark white if it
  is blended after them; and the driver's and compositor's log lines. The timing generator's CRC of
  what it sends could check the transform exactly; that is not built, since looking answers what
  matters.

## Limitations

- **HDR displays.** The AMD and Intel drivers light in HDR only a display on a connector. What is shown
  in HDR is a film in Viewer, Chromium where it composites on the GPU, and a program that
  describes its window so, through the window library or a Vulkan swapchain. A window in linear light
  brighter than white, as Vulkan's extended sRGB is, cannot be described. The XPS 13's panel also
  takes PQ, up to 500 cd/m², and says so only in its EDID's DisplayID extension, which is not read.
- **Half-float window buffers,** which linear spaces and wide translucent windows would need
  ([Window buffers in ten bits](#window-buffers-in-ten-bits)).
- **Links in 10 bits** from the AMD display engine, and saying a link's range explicitly, out of HDR
  ([The display engine](#the-display-engine)).

## Choices

1. **Displays are characterized automatically from their EDIDs,** near-sRGB ones snapped to sRGB,
   until a person chooses otherwise. On the laptop's panel this trades a uniformly paler picture for
   one whose ordinary colors are right and whose most saturated ones clip together.
2. **A wide display composes wide,** converting every undescribed window there.
3. **Programs describe their pixels parametrically,** never with an ICC profile.
4. **Colors outside a gamut are clipped.**
