# Intel GPU driver

`IntelGpu` drives the Xe3 graphics of the Dell XPS 13 DX13260's Wildcat Lake processor
(`8086:fd80`, display version 30.02): its display, the built-in eDP panel, which the driver
lights itself (G2 in the [bring-up plan](../xps13-proposal.md#display-and-gpu)) with variable
refresh (G4), its backlight and blanking, and a [monitor](#monitors) on each USB-C port (G3); and
its GTs (G5), set up with their GuCs scheduling and
managing their power ([The GT](#the-gt)), and the device is also a GPU programs draw with
through the [xe native context](#the-xe-native-context) (G7), which
[ANV](../../ports/mesa/README.md#anv) speaks.

Register offsets and the order of operations follow Linux's i915 and xe display code (MIT),
checked against traces of xe on the laptop: its probe, which powered the panel off and lit it again
at 5.4 Gbps, and its DPMS off and on. Where the trace and Linux 7.4's source differ, the driver
follows the trace, which is what ran on this machine. The files holding what the driver takes from
xe and i915 (the GT's rule tables, the GuC's interface, register names and fields, the PHYs'
tables and the logical ring context) carry Intel's notice after their own header, and the image
installs those notices as `/Desktop/Licenses/intelgpu`.

G1, the first step, kept the plane firmware lit and added its backlight and blanking; it worked on
the laptop on 2026-11-30, and G2 and G4 on 2026-12-01, every flip on time with the refresh fixed
and variable. What the log shows is under [On the laptop](#on-the-laptop).

## Binding

1. The bind reads pipe A's plane as firmware left it, which the driver may keep (below), and logs
   it. Under Linux, firmware left a 2560x1600 linear XRGB8888 plane at GGTT address 0xff000000,
   at the start of stolen memory.
2. It powers the AUX channel and reads the panel's EDID by I2C over AUX ([aux.cpp](aux.cpp)).
3. It reads the Video BIOS Table ([vbt.cpp](vbt.cpp)) from the ACPI OpRegion that PCI
   configuration register ASLS (0xFC) names: in mailbox 4, or where the ASLE mailbox's RVDA and
   RVDS put it, relative to the OpRegion from version 2.1. The XPS 13's OpRegion 3.2 keeps its
   7,391-byte VBT just past itself. Its LFP options ask for the panel entry whose PNP ID matches
   the EDID's, entry 1, which gives the panel power sequence (200, 1, 200, 50 and 500 ms for power
   up, backlight on, backlight off, power down and power cycle), a 200 Hz PWM backlight with a
   minimum of 6/255, and the eDP child device on port A with AUX A.
4. It plans the lighting (`plan` in [intelgpu.cpp](intelgpu.cpp)), reading the DPCD:
   - The mode is the EDID's preferred timing (2560x1600, 552.93 MHz, 120.002 Hz).
   - The bits per pixel are the EDID's color depth, 30 for the panel's 10 bits, or 24.
   - The link is the slowest that carries the mode at them ([mode.h](mode.h)), from the rates the
     sink's eDP 1.4 table and the C10 PHY's PLL tables share, below the VBT's limit and not among
     the rates it rejects, lanes counted up at each rate. The panel trains at 5.4 Gbps on four
     lanes, index 6 of its table, as xe's probe did.
   - The data and link M/N, the transcoder's timings and the variable refresh timing generator's
     line counts are Linux's arithmetic, and the watermarks and DBUF split
     ([watermarks.h](watermarks.h)) are skl_watermark.c's for one plane, linear or Tile4. A host
     test, `display_test.cpp`, checks each against the value xe wrote on the laptop. The timing
     generator's guardband is the whole vertical blank less the context latency, rather than xe's
     shorter one from its prefill model.
   - The core clock (CDCLK) must carry two pixels a clock. The one firmware chose, 288 MHz, does.
   - The panel power sequencer's delays are the larger of firmware's registers and the VBT's, as
     `pps_init_delays` takes them, and are written back.
   - Two surfaces of the mode fit in stolen memory, whose size GGC gives (56 MB). The cursor's
     pictures and [frame buffer compression](#frame-buffer-compression)'s buffer take what is
     left where it holds them.
5. If the plan fails, or `intelgpu.modeset=0` is on the command line, the driver keeps firmware's
   plane as G1 did ([Keeping firmware's lighting](#keeping-firmwares-lighting)), logging why.
6. Otherwise it reads the DMC firmware (below), maps its two surfaces into the GGTT with the flags
   firmware's entries had, powers down whatever firmware lit (the panel as [Blanking](#blanking)
   does, and a monitor plugged in as the machine started, on whichever pipe), sets
   up the engine's global state, and lights the panel. The first surface is where firmware's plane
   was, at the start of stolen memory, so where the layouts match the boot splash stays on the
   screen through the lighting.

## The display engine

[engine.cpp](engine.cpp) holds the engine's sequences and what its three pipes share, from these
parts: a pipe with its transcoder, plane, cursor, color blocks and interrupts
([pipe.cpp](pipe.cpp)); a port's DDI and the training of its link ([ddi.cpp](ddi.cpp)); its PHY
([phy.cpp](phy.cpp)) and AUX channel ([aux.cpp](aux.cpp)); the panel's power sequencer and
backlight ([panelpower.cpp](panelpower.cpp)); and a USB-C port ([typec.cpp](typec.cpp)) and its
monitor ([monitor.cpp](monitor.cpp)). The panel is always pipe A's. A host test,
`engine_test.cpp`, runs them against a simulated engine ([simulation](simulation/display.h)) that
answers their register accesses as Linux's code expects the hardware to, and fails what a wrong
order would break. Setting up, once:

- DC states off, through the DMC's wakelock where DC6 was allowed.
- The power wells: PG1 and pipe A's on, and pipe B's, pipe C's, PG2 and the Type-C PHYs' PICA
  well off, as Linux leaves them while the panel is lit. The VGA plane goes off first.
- The DBUF's four slices on with the trackers one pipe on a joined MBUS needs, the MBUS joined, and
  IPC. Every lighting from dark does all but IPC again, with the pipe's DBOX credits.
- The DMC loaded (below).

Lighting the panel takes, in xe's order:

1. DC states off, pipe A's well, the DBUF and MBUS, the AUX channel's power, and pipe A's DMC.
2. Panel power: the power cycle delay since it went off, then power and reset on, until the
   sequencer reports the panel on and idle.
3. The C10 PHY ([phy.cpp](phy.cpp)) over its message bus: the port clock, the lanes out of reset
   into their ready state, the PLL's twenty bytes from Linux's table without spread spectrum (as
   xe programmed it), the unused TX lanes disabled, the DDI's link symbol clock, and the PLL
   locked.
4. The transcoder's clock and DDI function, Intel's OUI and D0 in the sink's DPCD, then the
   die-to-die link and the DDI buffer, and link training as `intel_dp_link_training.c` does it for
   one 8b/10b link without repeaters: the link's settings (MSA timing ignored where the sink
   allows it, the lane count with enhanced framing, the rate by the sink's table), clock recovery
   with TPS1, equalization with TPS3 or TPS4 where the sink takes it, and each lane's swing and
   pre-emphasis as the sink asks, through the C10's `mtl_c10_trans_dp14` table. A failed training
   is tried once more.
5. The transcoder and pipe: MSA, source size, M/N, timings, the context latency,
   [the pipe's color](#the-pipes-color), the line time, the DDI function on, then the variable
   refresh timing generator, which from display 30 times every frame, set to the fixed refresh,
   and the transcoder on.
6. The plane at the next vertical blank: linear XRGB8888 with its watermarks and DBUF share, the
   other planes off and the cursor's share kept. A frame later the plane is compressed
   ([Frame buffer compression](#frame-buffer-compression)), then the backlight comes on, no
   sooner than the panel's backlight-on delay: the PWM's period, duty and enable, and the
   sequencer's backlight enable.
7. The AUX channel's power off until next needed, as Linux leaves it.

Darkening reverses it: compression, a frame before the plane, the backlight with its 200 ms
delay before the PWM stops, the transcoder and timing generator, the DDI function, the sink in
D3, the DDI buffer and die-to-die link, the panel's power, the PHY's PLL, pipe A's DMC, the MBUS
unjoined, the DBUF's slices but the first, pipe A's well, and DC6 allowed. The package C latency
(`LNL_PKG_C_LATENCY`) goes to all ones, as xe writes it with no pipe on. Xe also slows the core
clock then, which the driver does not. With a monitor lit, the MBUS, the DBUF and DC6 are left as
the monitor needs them ([Sharing the engine](#sharing-the-engine)). The DBUF, the MBUS and the latency follow xe's writes in
`blank-trace.txt.gz` of the 2026-11-30 capture; on the laptop the panel went dark and lit again with
them, across a suspend to idle (2026-12-06).

## Presentation

Callers draw into a pageset of packed XRGB8888. `flush` copies the rectangles flushed since that
surface was last shown into the surface not on the screen, writes the plane's surface address,
which the plane takes at the next vertical blank, and answers once the plane's live address shows
it, so nothing tears and a caller drawing a frame per flush draws one per refresh. A flip not
scanned out within 100 ms is logged.

The live address is read every millisecond until the GPU's interrupt runs
([The GT](#the-gt), step 5). From then on the display's interrupts arrive through it, and a flip
looks once and then at each interrupt of pipe A's: flip done and, while a flip waits, vblank, as
xe enables them on the laptop, which also enables the pipe's underrun, reported once per
lighting. Taking them resets the display's other interrupt blocks, as xe's probe does, since
firmware leaves some enabled. Each pipe's registers are in its power well, so lighting programs
them again and darkening clears them first. A timer wakes a flip still waiting at 100 ms; one
found landed only then, with no interrupt from the pipe meanwhile, is logged and flips go back
to polling. The log says "Flips land, and monitors come and go, by interrupt." once they do, and, once, if a flip
landed on a vblank without its flip done. The output reports the panel's EDID and its preferred
timing's refresh rate. The plane can also show a buffer a GPU client drew
([Presenting from the GPU](#presenting-from-the-gpu)) until the next `flush`.

### The cursor

Pipe A's cursor plane shows `Output.setCursor`'s picture, so moving the pointer redraws nothing.
Two 256 by 256 ARGB pictures sit after the surfaces in stolen memory, at GGTT 8 MB; where stolen
memory has no room for them, `setCursor` answers `kNoCall` and the compositor draws the cursor,
as it does when the driver keeps firmware's lighting. A new picture is copied, padded with
transparent pixels, into the one the cursor is not scanning out, once an earlier change has
landed. `moveCursor` writes CUR_POS with the hot spot taken off, then CUR_BASE, which arms both
for the next vertical blank, and with variable refresh pushes a frame, as a flip does. The cursor
turns on with its watermarks, which `watermarks.h` works out by xe's rules (xe kept its cursor
plane off in the captures), and off with them where it is hidden or entirely off the pipe.
Lighting leaves it off and the driver places it again; darkening turns it off first. The log says
"The panel's cursor plane shows the cursor." the first time it does.

### Frame buffer compression

While the picture is still, the plane reads a compressed copy of its surface rather than the
surface itself, as Linux's FBC does on this panel, so scanning out reads less memory. FBC A keeps
the copy in a compressed frame buffer (CFB) in stolen memory, after the surfaces and the cursor's
pictures. [fbc.h](fbc.h) sizes it as `intel_fbc.c` does and `display_test.cpp` checks it: each of
the panel's 2560-pixel lines takes 10,752 bytes (Wa_16011863758), 16.4 MB in all at 1:1, which
fits the 24 MB stolen memory has left. With less left the CFB is planned at 2:1 or 4:1, the most
each line may then take; where even 4:1 does not fit, or with `intelgpu.fbc=0` on the command
line, the plane is not compressed.

[pipe.cpp](pipe.cpp) drives FBC as `intel_fbc.c` does on display 30:

- Compression goes on once the plane shows a surface it can take: the compressor's clock ungated
  (wa_18038517565), the CFB's base, the CFB's stride where it is not the plane's, the control
  written without the enable and then with it (wa_14019417088), the dirty rectangle on, and a
  nuke, which has the compressor make the CFB again. FBC takes XRGB8888 in any layout, flat CCS
  included, but not XRGB2101010.
- A flip to a surface in the same format, stride and layout keeps compression on: as it lands
  the compressor makes again the lines FBC_DIRTY_RECT names. The driver names the whole plane, as
  Linux does without damage, since it does not know which lines of a client's buffer changed.
- Any other flip turns compression off and waits a frame before changing the plane (Display WA
  #1198). Compression comes back on once the flip lands, or, for a surface FBC cannot take, the
  compressor's clock is gated again.
- An underrun turns compression off until the driver restarts, as Linux leaves it.

The log says "Pipe A's plane is compressed: 1:1 at worst, into 16800 KB of stolen memory at
32512 KB." the first time compression goes on, and, once, at the first flip a second after that,
how many segments of the plane FBC held compressed (ILK_DPFC_STATUS2).

## The pipe's color

Each pipe's color blocks hold its output's `Output.setColor` transform
([The display engine](../../services/color.md#the-display-engine)). They convert the
blended picture, the cursor with it, between the planes and the transcoder: a pre-CSC LUT, the
pipe CSC and a post-CSC LUT, as Linux's `intel_color.c` programs them from display 14, but for the
last one's logarithmic mode. [color.h](color.h) turns a transform into their registers:

- **Degamma**, the pre-CSC LUT: 129 points evenly spaced from 0 to 1 in 3.24 fixed point, which the
  pipe interpolates between, and two for inputs past 1, held at 1. The one LUT serves all three
  channels, so a degamma table is taken only where its channels agree.
- **The matrix**, the pipe CSC: each coefficient a sign, an exponent code and a nine-bit mantissa,
  as `ilk_csc_convert_ctm` codes it, so its magnitude must be below 4. The pre-offsets are zero and
  the post-offsets the matrix's fourth column, from -1 to just below 1, held at those ends.
- **Regamma**, the post-CSC LUT in its logarithmic mode: 510 points in sixteen bits, which the pipe
  interpolates between, a share of them in each power of two from 2^-24 to 1. What encodes light is
  steepest at black: the first of 1024 even steps, as 10-bit mode has, would pass over the 3 darkest
  of sRGB's 255 levels, and over 150 of PQ's 1023 codes on a display of 1000 cd/m². Linux does not
  use this mode; the points and their coding are from Intel's display reference for Alchemist, whose
  display is version 13 ("12 bit Logarithmic Gamma Mode"). Its channels may differ, as a profile's
  calibration curves do. It takes no curve that falls, so where a table's does, the channel is held
  at the most it has reached.
- **A regamma table alone**, with no degamma, as [HDR on the built-in
  panel](../../services/color.md#hdr-on-the-built-in-panel) uses: the LUT in its 10-bit mode, 1024
  points of ten bits, one for each value of the picture's ten bits. The pipe takes the point below
  an input, with no interpolation.
- **Inputs past 1** come out of either as the channel's 1 does.

sRGB's curves, and [HDR's](../../services/color.md#hdr-displays), are worked out into the LUTs, a
table is sampled between its points, and a stage left as the identity is bypassed. A transform the
blocks cannot hold is answered with `kInvalid`: a matrix of other than twelve numbers or with one
not within ±4, a table with fewer than 2 or more than 4096 points a channel, a degamma table whose
channels differ, or one of HDR's curves in the other's place. The host test `color_test.cpp` checks
the coding against the registers xe wrote on the laptop for Hyprland's identity matrix, and that the
logarithmic mode's points, interpolated, come within a code of ten bits of what they should: PQ at
every light, and every shade of a picture with and without the night light and through a profile's
table.

From display 30 the LUTs are double-buffered as the CSC is (Linux's `HAS_DOUBLE_BUFFERED_LUT`), so
the driver writes them while the pipe scans out, then GAMMA_MODE and PIPE_CSC_MODE, which arm them
all for the next frame; with variable refresh it pushes a frame, as a flip does, so that frame
starts at once. The registers are in the pipe's power well, so the driver keeps the transform and
lighting programs it again: it lasts across blanking and suspending, and one given while the display
is dark is shown when it lights.

A transform given `withPicture` waits in `Output` until the next `flush` or `present`, and
`Pipe::flip` then writes it, the cursor if that was set or moved meanwhile, and the plane together,
so that all three are latched at one vertical update. The LUTs cannot be written while an earlier
transform is still armed, so the flip first waits for that one's frame, and
none of the registers may be written across the line where they are latched: `Pipe::avoidLatch` reads
the scanline and, within 100 µs of that line, waits until it has passed, as Linux does.
`colorWithAFlip` in `engine_test.cpp` checks this against a simulated display that latches each
register as the hardware does, at a fixed refresh and a variable one.

Firmware's lighting, kept by the fallback, answers `kNoCall`
instead and reports no color transform, so the compositor converts as it composes. At debug level
the log shows each new transform's stages and coefficients ("The pipe converts what it shows:
...").

## Variable refresh

G4. From display 30 the variable refresh timing generator times every frame: a frame lasts from VMIN
to VMAX lines, ending at the flip line once a frame has been pushed. At fixed refresh all three are
the mode's vertical total. Where the panel or a [monitor](#monitors) can take variable refresh, as
Linux's `intel_vrr_is_capable` decides (the sink ignores the MSA's timing, DPCD 007h bit 6, and is
not behind a branch device, and its EDID's range limits are more than 10 Hz apart with continuous
frequencies, and hold the mode's refresh rate), the mode is offered with a minimum refresh rate: the
EDID's, 30 Hz on the XPS 13's panel, whose frames reach the 6,776 lines `intel_vrr_compute_vmax`
gives. `Display.configure` with that minimum turns it on, and the compositor asks for it wherever it
is offered, unless a person turned it off for that display ([Coordinates and
scaling](../../services/windows.md#coordinates-and-scaling)). Then VMAX is that frame length, each
flip writes TRANS_PUSH's send bit after the plane's surface so its frame starts at once, and package
C states lose their line time (LNL_PKG_C_LATENCY's none, as xe writes with variable refresh). So the
display refreshes as often as the picture changes, the panel up to 120 Hz, and at its slowest while
it is still. The link's DOWNSPREAD_CTRL asks the sink to ignore the MSA's timing at every training,
as xe's did, so turning variable refresh on or off takes no modeset, as Linux's fastset does it. The
setting is kept across blanking.

The mode is offered without variable refresh when the driver keeps firmware's lighting.

## The backlight

The PWM's period is firmware's, or the VBT's frequency in cycles of the 38.4 MHz clock (192000,
200 Hz, on the XPS 13), and its duty cycle is the brightness: `setBrightness`'s level runs from the
VBT's minimum, 6/255 of the period on the XPS 13, rounded as Linux's `cnp_setup_backlight` rounds
it, to the whole period. Linux's lowest brightness is the same duty cycle, and the XPS 13's own
table in the OpRegion's backlight mailbox maps 0 to 100% to duty cycles linearly, from none to
the whole period. The driver starts at the level firmware left. The brightness keys reach
the compositor as ACPI video notifications, and it sets the level
([Brightness](../../services/windows.md#brightness)). While blanked the level is kept for the next
lighting.

## Blanking

Blanking darkens the panel as above, as Linux's DPMS off does; unblanking copies the whole frame
into the surface on the screen and lights the panel again, which takes the panel's power cycle and
power-up delays, about 0.7 seconds on the XPS 13. While dark, with the DMC loaded, DC6 is allowed,
and with pipe A's well and PG2 off the DMC can enter it. A monitor's output blanks the same way,
its link off and the monitor told to sleep, and unblanking trains the link again.

## Suspending

A suspend to idle, the XPS 13's only sleep, keeps the display engine powered and as it was: the
driver asks its bus to leave the function in D0 (`keepsPower`,
[drivers/README.md](../README.md#suspending-to-idle)). It darkens the panel and the monitors as
[Blanking](#blanking) does, as Linux turns the display off for s2idle, so the engine reads no memory while the machine sleeps, with DC6 allowed. Flushes
meanwhile only gather their rectangles. A buffer the GPU service presents meanwhile is held, as a
suspended driver holds requests rather than failing them: the compositor does not know the
machine is going to sleep, and a pass it began just before, as Chromium draws a frame, would
otherwise fail its present and leave the GPU. The present is answered once waking has lit the
panel with that buffer, and a later present or a flush takes its place. Waking lights the panel
again with the whole frame, or the buffer held, unless it was blanked, about 0.7 seconds as
unblanking takes, and then each monitor that is still plugged in; one that is not is put out.
Firmware's lighting, kept by the fallback, stays as it is through a suspend to idle. A suspend to
RAM is refused.

The GTs are left to their GuCs, which put an idle one in RC6 (MC6 for the media GT) asleep as
awake. Waking logs how many times the DMC entered DC5, on the way to DC6 or not, since the panel
went dark, and, unless the driver left the GTs alone, how many seconds each slept. A GT that stays
awake, or a display engine still asking for memory, keeps the processor package out of its deep
idle states. Linux goes further for s2idle: it stops the GuCs, turns the display engine off as far
as DC9 and puts the function in D3.

## Monitors

A monitor on either USB-C port is an output of its own, `DP-1` on Type-C port TC1 through pipe B and
`DP-2` on TC2 through pipe C, beside the panel's output 0. [display.cpp](display.cpp) serves the
three (`IntelDisplay`), each through [output.cpp](output.cpp)'s `PipeOutput`, which draws, flips,
blanks and presents alike for all. A monitor is dark until `Display.configure` lights it, in RGB at
10 bits a color where it takes them and the link carries them, and otherwise at 8, with
[variable refresh](#variable-refresh) where it takes that, and in [HDR](#hdr) where it takes that
and the caller asks.

### The port

The Type-C subsystem (TCSS) gives a port's PHY to the display engine or to USB by what is plugged in.
[typec.cpp](typec.cpp) takes it for a display in DisplayPort's alternate mode as `intel_tc.c` does
from display 14: the subsystem told of a power request through its mailbox (Wa_14020908590), the
request, the port ready and its power on, and the PHY's ownership taken. The pin assignment the
cable was given says how many of the link's lanes the display has: four, or two beside USB. The
PICA's power well holds these registers and is on while either port is claimed. A port is claimed
to read what is plugged in and while its monitor is lit, and given back otherwise, so DC6 is allowed
while all is dark.

Its PHY is a C20, whose PLL settings for RBR to HBR3, from Linux's `mtl_c20_dp_*` tables, are written
to the PHY's SRAM over the message bus, into the context not in use, before the vendor register that
switches to it. Drive levels are the `mtl_c20_trans_dp14` table's. With two lanes, the PHY's second
lane is USB's and is left alone.

### What is plugged in

Hot plug is the PICA's interrupt through the south display's, which the GPU's interrupt carries as
it does flips: a long pulse as a display comes or goes, a short one where it asks for attention.
Before the GPU's interrupt runs, or without it, the driver looks at both ports every two seconds. A
long pulse has the monitor read over AUX ([sink.h](../displayport/sink.h), as the AMD driver reads
one): its DPCD, for an adaptor how many displays are behind it and the TMDS clock and color depth
its port passes, and its EDID. A display that does not answer, or gives no EDID, is tried five more
times a second apart. It is logged as `DP-1: DELL U2720Q (DEL-...), 597x336 mm, preferring 3840x2160
at 59.997 Hz over DisplayPort (DPCD 1.4, 4 lanes at HBR2, enhanced framing), 4 lane(s) of the
cable.`

The modes offered are its EDID's detailed timings without interlaced ones, those larger than
3840x2160, those faster than an adaptor or the display behind it takes, and those the fastest link
both ends and the cable share does not carry at 8 bits a color. A mode is lit at 10 where the EDID
gives that depth, or behind an adaptor's HDMI port where the port and HDMI's vendor block give 30-bit
deep color and the TMDS clock, a quarter faster for it, is within what both take (`Sink::takes`),
and where the link carries it.

A lit monitor that goes away puts its output out, and one whose short pulse or return finds the
link's training lost is darkened and lit again. If it does not light, its output is put out.

### Lighting one

After the engine makes room (below), in xe's order: PG2 and the pipe's power well on, the pipe's DMC
let run (pipe C's registers written again, which its power well loses), the PHY's PLL, the DDI, the
sink woken, single-stream transport and an adaptor's HDMI output asked for, and the link trained at
the slowest rate and fewest lanes that carry the mode, as the panel's is. A link that does not train
twice is followed by the next that carries the mode, within what the failure showed: fewer lanes
where some did not recover their clock, and otherwise a slower rate (`dp::without`). Once none left
carries the mode at 10 bits a color, it is tried at 8. What was learned holds until the monitor is
plugged in again, so modes it leaves no link for are no longer offered. Then the pipe, its
transcoder and its plane start as the panel's do.

The picture is the driver's framebuffer copied into one surface in system memory, uncached in the
GGTT and written back from the processor's caches, with the cursor's two pictures after it. It
holds until a GPU client presents, and is freed as the output is put out.

### HDR

A mode is offered in HDR (`OutputMode.hdr`) where the display's EDID says it takes PQ and BT.2020 RGB
(`display::color::hdrOf`) and its DPCD that it reads colorimetry from a VSC packet, as Linux asks
of one. The caller's transform makes the picture PQ in BT.2020
([HDR displays](../../services/color.md#hdr-displays), [The pipe's color](#the-pipes-color)), and
lighting it differs in what the display is told: the stream's attributes leave how pixels are encoded
to a VSC packet (TRANS_MSA_MISC bit 14), which says BT.2020 RGB, and a second packet carries CTA-861.3's
metadata, the display's own primaries and peak. [packets.h](../displayport/packets.h) builds both, as
the AMD driver sends them, and `Pipe::sendPacket` has the transcoder repeat them every frame, as
`hsw_write_infoframe` does. Where the mode is sent at 8 bits a color, the pipe dithers. Going in or
out of HDR lights the monitor again.

### Sharing the engine

`makeRoom` and `giveBack` in [engine.cpp](engine.cpp) change what the pipes share around a pipe that
lights or goes dark, in the order of `intel_atomic_commit_tail`, so no pipe is ever left with less
than it needs:

- **The display buffer.** Pipe A or B alone has all of it over a joined MBUS. Otherwise A has the
  first half, and B and C the second, by their widths ([watermarks.h](watermarks.h), `shares`). A lit
  pipe's share shrinks, and a frame passes, before another's takes its place.
- **The core clock.** Raised, where a pixel clock needs more than twice firmware's, or a monitor's
  [sound](#a-monitors-sound) more than firmware's, to the slowest that is enough ([cdclk.h](cdclk.h)), and back once it does not. Its PLL crawls to the new ratio
  and the squash waveform changes while the pipes run. The fastest, 480 MHz, takes pixel clocks to
  937.5 MHz.
- **The power controller** is told the pipes, the core clock, the fastest link and the most memory
  bandwidth (`XELPDP_INITIATE_PMDEMAND_REQUEST`) while a monitor is lit, before the change where
  more is needed and after it where less is, and firmware's values once none is.
- **The package C latency** is the longest line time's of the lit pipes, or none while a lit pipe's
  refresh varies.

### A monitor's sound

The codec that carries monitors' sound (`8086:2823`) is in the display engine, but answers on the
audio controller's HD Audio link, so [IntelAudio](../intelaudio/README.md#monitors) drives it and
this driver does what the display engine's side needs, as i915's `intel_audio.c` has it. It
presents a third class for that, `display-audio` ([displayaudio.capnp](../displayaudio.capnp)),
which [sound.cpp](sound.cpp) serves:

- `power` powers the codec for as long as any caller asks, which keeps the DMC from DC5 and DC6,
  and raises the signal that has it wake on its link. A caller that goes away no longer asks.
- `monitors` lists the lit monitors whose EDID takes two channels of LPCM at 48 kHz, each with its
  port, name, model and a count that moves each time it is lit.

[audio.cpp](audio.cpp) has a pipe take sound once its picture runs: the output marked present for
the codec, a frame, and the time stamps' ratio left to the hardware. It is undone, over two frames,
before the pipe stops. The time stamps are made from the core clock, so their ratio is written
again around each change of it, and a pipe with sound keeps that clock at 192 MHz or more, twice the
codec's.

A suspend to idle takes the codec's power away once the monitors are dark and gives it back on
waking; `power` returns `kNotReady` in between. The list keeps the monitors through it, and
changes only once each has been lit again or put out, so sound returns to a monitor that was
playing instead of moving to the speakers.

## The display microcontroller

The DMC saves and restores the display engine across DC5 and DC6. The driver reads
`/Desktop/Firmware/i915/xe3lpd_3002_dmc.bin` ([firmware/README.md](../../firmware/README.md#i915)),
version 2.31, the newest linux-firmware has for display 30.02 and the one Linux loaded on the
laptop. [dmc.cpp](dmc.cpp) reads it as `intel_dmc.c` does: a CSS header, a package header naming
five images (the main DMC and pipes A to D's), and each image's version 3 header, register list and
program; the file's images all match every stepping. Loading writes each image's handlers off, its
program and its registers, with the pipe DMCs' events made FALSE, as Linux leaves them when nothing
uses the flip queue or DC balancing, then the flip queue's selection and DC_STATE_DEBUG's masks.
A pipe's DMC is let run while it is lit. Without the file the driver lights the panel with no
DC states.

DC6 is allowed only while every pipe is dark. With one lit, the DMC cannot enter DC5 or DC6 without
PSR or Panel Replay, which Linux keeps off on this panel, so the driver keeps DC states off and its
flips need no wakelock.

## Keeping firmware's lighting

The fallback is G1, the driver's first step: firmware's plane kept as it is, if it is enabled,
linear, uncompressed XRGB8888 at the start of one run of GGTT pages, which the processor can
write. Its surface is found through the GGTT, eight megabytes into BAR 0; from graphics 12.70 an
entry marked "device memory" holds an offset into BAR 2, whose first eight megabytes are the GGTT
and the rest stolen memory, as xe's `detect_bar2_integrated` says. PciBus publishes BAR 2 empty
rather than size it ([Enumeration and matching](../README.md#enumeration-and-matching)), so the
driver reads its address from configuration space and maps the surface through a physical
pageset, which its manifest's `physical-memory` right allows. `flush` copies rectangles into it, so
a copy can tear; the backlight is the PWM firmware left running; and blanking puts the plane out and
the backlight off, keeping the panel and link powered. If firmware's plane is not one the processor
can draw into, the device is declined and FirmwareFb shows the screen.

## On the laptop

The log should show, in order: the firmware plane and BAR 2; the panel as `SHP` `LQ134Z1` with its
EDID, preferring 120.001 Hz; VBT 266, entry 1 chosen by the EDID's PNP ID, with the power sequence
above; DMC firmware 2.31 with five images; "lighting 2560x1600 at 120.001 Hz, variable down to
30.000 Hz, 10 bits a color, over 4 lanes at 540000 kHz (rate table index 6); core clock 288000 kHz;
panel delays 200, 1, 200, 50, 500 ms"; "The panel's link trained: 4 lane(s) at 5.40 Gbps" with the
drive the panel settled on; and "the eDP panel lit by the driver, keeping firmware's picture". The
screen goes dark for about a second at the bind, as it does under Linux's probe.

Then the compositor's "Lit output 0 at 2560x1600, 120.001 Hz, variable down to 30.000 Hz" and
the driver's "The panel's refresh is variable"; `displays` lists the mode with "variable down to
30.000 Hz". Under Linux with variable refresh on, the trace shows VMAX 0x1a77 written and TRANS_PUSH
sent; a still screen should refresh at 30 Hz, which a camera or the frame counter (PIPE_FRMCOUNT,
0x70040) shows.

The panel's primaries are wider than sRGB's, so the compositor composes in them and gives the pipe
sRGB's curves around a matrix that is the identity but for the night light: "Output 0's display
engine converts its own primaries to its display: 1.0000 0.0000 0.0000 / ...", and ", warmed" with
the night light's gains on the diagonal once it has eased in. The night light's steps then change
only the pipe's matrix, so none of them logs "stops composing on the GPU".

If the panel stays dark, the error before the last line says which step failed. Booting with
`intelgpu.modeset=0` keeps firmware's lighting instead.

## The GT

Beside the display, Wildcat Lake has two GTs, as xe names them: the primary GT (graphics 30.03:
the render, copy and compute engines) and the media GT (media 30.02: video decode and enhancement,
and the GSC), each with its own copy of the GT registers, the media GT's 0x380000 further into
BAR 0, its own forcewake and its own GuC, the microcontroller that schedules its engines and
manages its power. [gpu.cpp](gpu.cpp) brings them up once the panel is lit, so the screen never
waits for them, in the order of xe's probe on the laptop, whose register writes the host test
`gt_test.cpp` checks the arithmetic and tables against. Booting with `intelgpu.gt=0` leaves them
alone.

1. It reads each GT's `GMD_ID` and goes no further unless they are 30.03 and 30.02.
2. It reads the GuC firmware, `/Desktop/Firmware/xe/ptl_guc_70.bin`
   ([firmware/README.md](../../firmware/README.md#xe)), checking its CSS header as xe's
   `parse_css_header` does: 70.83.0 with a 384-byte signature, which the boot ROM reads from
   memory, and 9 MB of private data the GuC asks for in its ADS. Then the HuC's firmware (see
   [The HuC](#the-huc)), without which the GTs come up all the same.
3. With each GT's forcewake domain awake ([gt.cpp](gt.cpp)), it programs the GT's PAT, the 32
   memory types the GGTT's and page tables' entries name, as `xe3_lpg_pat_table`: multicast under
   the steering semaphore on the primary GT, plainly on the media GT.
4. Its own memory is system memory the device handle allocates, mapped write-back into the driver
   and into the GGTT at PAT index 2, write-back and coherent both ways, as xe maps its own buffers
   ([memory.cpp](memory.cpp)). Its GGTT addresses start at 48 MB, above the display's surfaces and
   the WOPCM's 8 MB the GuC cannot see through the GGTT, and stay below 0xfee00000, above which
   the GuC cannot reach. Each update empties the GGTT's write buffer and invalidates each GT's
   GuC TLB through its descriptors. The GuCs' page fault queues are physically contiguous and
   mapped at PAT index 3, uncached, as xe maps them.
5. It takes the GPU's one MSI ([interrupts.cpp](interrupts.cpp)), first resetting the interrupt
   tree as `xe_irq_reset` does: every GT source disabled and masked, the PCU's and GU_MISC's
   blocks too, and the display's master enable off until the display takes its interrupts
   ([Presentation](#presentation)). Each interrupt is walked as `dg1_irq_handler` walks it: the
   master tile register off, the graphics master, each bank's bits and the identity of each, the
   display's when the master names it, then the master on again. The GuCs report as class
   "other", instances 0 and 16.
6. For each GT in turn, the GuC's first load, as `xe_guc_min_load_for_hwconfig` makes it
   ([guc.cpp](guc.cpp)):
   - The WOPCM's GuC part must be locked, as the XPS 13's firmware leaves it (6 MB for the
     primary GT's, 5,136 KB for the media GT's, 832 KB each, under Linux); the driver does not
     partition it.
   - A GuC already running, as one this driver loaded before it restarted would be, is reset first.
   - The minimal ADS: the scheduling policies, no engines, the doorbells, and the private data.
   - The GT raised to its fused maximum (2,500 MHz and 1,200 MHz), the parameters (the log's and
     ADS's addresses, no workarounds or features, the log off, the device ID), the shim, the
     doorbells, the ARAT interrupt, the signature's address, and the DMA of the header and code into
     the WOPCM at 8 KB.
   - `GUC_STATUS` every 10 ms until the microkernel says it is ready, up to 3 s, or either it or
     the boot ROM reaches a state it does not leave, which is logged with what it means. Under
     Linux the GuC took 10 and 19 ms.
   - On the primary GT, the hardware configuration table (`GET_HWCONFIG`, twice: its size, then
     its copy), logged entry by entry as xe's debugfs prints it.
   - The GuC's interrupt unmasked and its command transport ([ct.cpp](ct.cpp)) registered with six
     self-configuration KLVs and enabled (`CONTROL_CTB`): a descriptor for each direction, 16 KB
     of requests to the GuC and 128 KB from it.
7. Then the GT's setup ([gt_setup.cpp](gt_setup.cpp)), from what the GT reports of itself: its IP
   version and stepping, and its fuses (the DSS, the L3 nodes and banks and the compute engines on
   the primary GT; the decode and enhancement engines on the media GT), logged with the engines
   they leave. The part of xe's rule tables (Linux 7.4-rc5) that can apply to graphics 30.03 and
   media 30.02 is evaluated against them entry by entry, under xe's names: the engines present
   (the GSC's only with its firmware, which the driver does not load), the GT's and each engine's
   save-restore lists (workarounds, tunings, engine defaults and register whitelists), each
   engine's context list, the steering of multicast registers, and the out-of-band workarounds the
   code consults. Entries for other IP versions are not ported, and other versions are refused.
   Then, in the order of xe's probe trace: compression's one-way coherence, the engines' user and
   flush interrupts, power gating (render on the primary GT; media and each decode engine's on the
   media GT), and with every domain awake the GT's list, the global MOCS, and each engine's list, a
   hardware status page and its idle delay (5 us, for Wa_14025941587 and Wa_16023105232). The
   host test checks the result for the laptop's fuses against the lists xe 7.2.15's debugfs printed
   there, with what 7.4's rules add (`RING_PSMI_CTL` on every engine, `FF_SLICE_CS_CHICKEN1` on
   rcs0).
8. The GuC's full load: reset (waiting first for a running GuC's SRAM handling, where
   Wa_14025883347 applies), on the media GT the HuC's upload, then the full ADS: the engines and their GuC numbering, each engine's
   register list for the GuC to restore after resetting it (multicast registers with their
   steering), the golden contexts' places, the registers the GuC captures at a hang
   ([Hangs](#hangs)), the page fault, fault response and
   access counter queues (64 KB each), the doorbells, and the workaround KLVs xe's rules give for
   the GT and the firmware's version; and the parameters with SLPC, lite restore and the
   workaround bits xe's rules give (the dual queue, on the GT with compute engines).
9. Its communication again, then each engine class's default context, recorded as
   `xe_gt_record_default_lrcs` does (see [Submission](#submission)) and copied into the ADS,
   where the GuC restores it after resetting an engine.
10. Over the command transport, the opt-in features (extended CAT error types, and on the primary
    GT dynamic context switch inhibition) and the primary GT's render and compute yield, each
    answered. From here GGTT updates are invalidated through the GuC (`TLB_INVALIDATION`, in order
    with what is sent to it after), as xe's `send_tlb_inval_ggtt` does once submission is enabled;
    before, through the GT's registers.
11. SLPC: reset with its shared data until its state is running, DCC off, IBC version 3 on the
    primary GT, its frequency range kept within the fused one (RPn to RP0), the compute strategy and
    the base power profile; then RC6 handed to the GuC (`SETUP_PC_GUCRC`). On the media GT, the
    GuC then authenticates the HuC. The domains are let go, so the GT can sleep.
12. A batch storing a value runs on every engine, with the domains let go, and the value is
    checked, logging how long each took.
13. Once both GTs are up, a VM with page tables of its own is checked on every engine (see
    [Page tables](#page-tables)).

### The HuC

The media GT's HuC is a microcontroller the video engines hand work to that is not theirs, such
as bit rate control. [huc.cpp](huc.cpp) loads it as xe does on this platform:

- Its firmware, `/Desktop/Firmware/xe/ptl_huc.bin` (release 10.3.3,
  [firmware/README.md](../../firmware/README.md#xe)), is a code partition directory, checked as
  xe's `parse_cpd_header` checks it: the `HUCP.man` manifest gives the version, and the `huc_fw`
  entry is a CSS header, 648,512 bytes of code and a 384-byte signature, as a GuC image is laid
  out. Missing or otherwise, the driver logs it and the GPU goes on without a HuC.
- After the media GuC's reset in its full load, the DMA engine copies the header and code from the
  GGTT into the bottom of the WOPCM (`HUC_UKERNEL`), below the GuC's part.
- Once that GuC runs its power management, it is asked to authenticate the HuC
  (`AUTHENTICATE_HUC` over the command transport, with the signature's GGTT address), and
  `HUC_KERNEL_LOAD_INFO` is waited on, up to 100 ms, until it says the HuC may run. The log says
  "HuC 10.3.3 runs, authenticated by the GuC". A failure leaves the GT working without it, as xe
  goes on.
- Clients asking `UC_FW_VERSION` for the HuC get its release where it runs, and `-ENODEV`
  otherwise, as from xe ([The xe native context](#the-xe-native-context)).

xe has the GSC authenticate the HuC a second time, which protected content needs, once the GSC's
own firmware is loaded on its engine. The driver loads neither, as it offers no protected content;
under Linux on the laptop both authentications were made (`HECI1_FWSTS5` 0x000a0003, HuC status
0x00500001).

### Submission

[submission.cpp](submission.cpp) runs jobs on the engines through the GuC, as xe's GuC submission
does for an exec queue of width one; [lrc.cpp](lrc.cpp) builds the contexts and the commands the
rings run, and the host test checks them against the default contexts xe's debugfs printed on the
laptop.

- A queue's context is one buffer in the GGTT: a 16 KB ring, the context image (the
  per-process status page, the register state and the engine state: 16 KB for render, 12 KB
  for compute, 8 KB for the others) and a page for the workaround batch the engine runs after
  restoring it, which records which engine runs the context (`setup_utilization_wa`). A page beside
  it takes the sequence numbers jobs write as they start and finish, and the context's timestamp
  as its last job finished ([Watching the GPU](#watching-the-gpu)). The register state comes
  from the class's default context, or before that is recorded from xe's offsets table for the
  class, with restoring the engine state inhibited.
- The first job registers the context with the GuC (`REGISTER_CONTEXT`, the KMD's high priority,
  a 1 ms time slice, a 640 ms preemption timeout) and enables its scheduling; later ones only ask
  the GuC to schedule it. A job is the commands xe's ring ops write for the engine's class: the
  context timestamp copied, caches invalidated on render and compute, the start sequence number,
  the batch, a flush that waits for its work, the context timestamp stored again, the finish
  sequence number, and the user interrupt, which wakes whoever waits on the queue. Its ring holds
  up to 55 jobs.
- A queue is retired by disabling its scheduling and deregistering it, each answered by the GuC.
  Contexts that hung ([Hangs](#hangs)), or whose memory access the GuC refused, are lost and take
  no more jobs.
- Each class's default context is the first engine's context after running the class's context
  settings (`emit_wa_job`: masked and whole registers by one `MI_LOAD_REGISTER_IMM`, the others
  read, modified and written through the command streamer's GPRs, steered where multicast), saved
  by switching to a second context.

A queue without a VM (the driver's kernel queues) runs its batches from GGTT addresses; one in a
VM runs them through the VM's page tables.

### Hangs

A job that does not finish loses its queue, and with it the context it ran in, three ways
([submission.cpp](submission.cpp), [gpu.cpp](gpu.cpp)); each is logged with the queue's owner:

- **The GuC** resets a context that does not give up its engine within its preemption timeout
  (640 ms) when another context wants it: it resets the engine, puts back the engine's other
  contexts and tells the driver (`CONTEXT_RESET`).
- **The job timeout** is xe's 5 s (`job_timeout_ms`). While any queue holds unfinished jobs, a
  watchdog looks each second, and checks a queue once the same job has been its oldest for 5 s,
  then every 5 s, as xe's `check_timeout` does. The job has hung if the context's timestamp has
  not moved since the last check, or it has run for the timeout, less 5% (the timestamp the job
  stored as it started, against the context's: the image's, or the engine's `RING_CTX_TIMESTAMP`
  while the context runs). A client's hung queue is lost: the driver logs the engine's registers
  as it reads them then (the instance list below), and has the GuC disable the context's
  scheduling with a preemption timeout of 1 us, so the GuC preempts it at once or resets the
  engine. A job the GuC has not started, a hung job of the driver's own, or a GuC that does not
  answer within 5 s needs a GT reset.
- **A GT reset** (`xe_gt_reset`) also follows when the GuC says it could not reset an engine
  (`ENGINE_FAILURE_NOTIFICATION`), posts a crash dump or takes an exception. The GuC's log is
  dumped, clients are held, every queue's registration with the GuC is forgotten and those with
  unfinished jobs are lost, and `GDRST` resets the whole GT (`GRDOM_FULL`) with every domain awake.
  The GT is then brought back as at start: the PAT, the GT set up again with the same status
  pages, the GuC's full load (on the media GT with the HuC uploaded and authenticated), the
  default contexts given back, its configuration, SLPC and RC6, and a batch run on each engine.
  The queues left start at their ring's tail and register again with their next job. The display
  goes on throughout. A reset during a compression clear loses the copy engine's queue, so nothing
  is compressed afterwards ([Compression](#compression)). A GT that does not come back, or more
  than eight GT resets in a minute, stops the driver serving clients, which move on as to the CPU.

A program whose work hangs more than three times in a minute, counting the GuC's resets and the
job timeout, is no longer served, and a virtual machine's programs are blamed one by one
([virtual machines](../gpu.md#virtual-machines)), as with the AMD driver. A GT reset blames no program,
since a client's hang that leads to one was counted already.

[gpuhang](../../apps/gpu/gpuhang.cpp) hangs the GPU as a client can: `loop` runs a batch on rcs0
that jumps to itself after an `MI_ARB_CHECK`, which the job timeout takes off; `spin` the same
without the check, which cannot be preempted, so the GuC resets rcs0 to stop it; and `fault`
writes where its VM, which has no scratch page, maps nothing. It reports when its context was
lost, whether its queue was banned, and whether a new context's work then runs on rcs0 and vcs0.
None of these has run on the laptop. Nothing a client is known to do needs a GT reset, so that
has run nowhere.

As the GuC resets a context it captures registers, as it does for xe:

- The ADS lists what it captures, xe's lists for graphics 30 ([capture.cpp](capture.cpp)):
  `FORCEWAKE_GT` for the GT; `RCU_MODE` for render and compute and `SFC_DONE` for video
  enhancement; and for each engine its ring's head, tail, start and control, `ACTHD`, the batch
  address, `IPEHR` and `INSTDONE`, the error and interrupt registers, the execlist status and the
  current context. xe's steered `INSTDONE` copies for each DSS are left out.
- The GuC writes the values into its log's capture buffer and says so
  (`STATE_CAPTURE_NOTIFICATION`). The driver reads the groups between the buffer's read and
  sampled write pointers, moves the read pointer past them and gives the buffer back
  (`LOG_BUFFER_FILE_FLUSH_COMPLETE`), keeping the last eight groups. With the reset notice it logs
  the group holding the reset context, a line each for the GT, the engine class and the engine:
  "GT0: rcs0, context 7: HWSTAM 0x..., RING_HWS_PGA 0x..., ...", 64-bit registers whole.

The GuC's own log runs at xe's default level, so its 64 KB event buffer holds only the entries it
always makes, and nothing reads it while the GuC runs. When the GuC posts a crash dump or takes an
exception, the driver logs the log, once a boot: the state of its three buffers, then the event and
crash dump buffers in base64, 720 bytes to a line ("GT0: GuC log event 002d0 ..."), which only
Intel's tools decode. `intelgpu.guclog=N` on the command line turns on the verbose log at level N,
0 to 3 (xe's `guc_log_level` N + 2).

### Page tables

[vm.cpp](vm.cpp) gives each VM its own page tables, which [ppgtt.cpp](ppgtt.cpp) builds as xe_pt
does for Panther Lake: five levels of 512 entries (xe's `vm_max_level` of 4) over 48 bits
(`va_bits`), so the root uses only its first entry, each table a page of system memory the GPU
walks by its device address, so VMs take no GGTT space. With four, the GPU took the root for the
fifth level and faulted a level down. A context in a VM names
its root in its register state, with the VM's address space ID (ASID), and its descriptor
selects PPGTT mode.

- The GPU does not snoop the processor's caches when it walks these tables (xe's `has_cached_pt`
  is false for Panther Lake and Wildcat Lake, so xe maps them write-combining). The driver can
  map memory only write-back, so it writes each table back to memory once it changed, by
  `CLFLUSH` on each line, a new table before the entry that points at it, and names tables with
  the uncached PAT index 3. (The `cacheWriteback` system call does nothing on x86, where every
  other device snoops.) Without that the GPU read zeros where entries were, and every job
  faulted.

- A VM made with scratch pages, as Mesa asks for, reads zeros and drops writes wherever nothing
  is mapped: empty entries are NULL entries of their level up to the 1 GB one, and above it point
  at shared scratch tables, one a level, ending in NULL 1 GB entries, as `xe_vm_create_scratch`
  makes them. Mapping to nothing
  (`DRM_XE_VM_BIND_FLAG_NULL`) writes NULL entries, as large as the range allows.
- Mappings carry the PAT index the mapping gives. A client's may not take an index the hardware
  reserves or one the GPU does not snoop through (the processor caches every page it maps
  write-back, so these would read stale data), which leaves one compressed index, 16, under the
  rules in [Compression](#compression). The driver's own mappings may take any index the
  hardware has.
- Each part of a mapping takes the largest entry it can, as `xe_pt_stage_bind` chooses: a 1 GB
  or 2 MB leaf where the mapping covers that aligned span, its memory runs on unbroken from an
  address aligned alike, and no table holds the place; otherwise 4 KB entries, each marked as
  one of a 64 KB run (`XE_PTE_PS64`) where its aligned 64 KB lies within the mapping and its
  memory runs on from a 64 KB-aligned address, so the GPU can hold the run as one translation.
  Behind the IOMMU a buffer is one run of device addresses, aligned to 2 MB or 64 KB if it is that
  long (`deviceAllocate`), so all of it but its end can take larger entries. With `iommugpu=0` the
  addresses are its pages', in the largest blocks free up to 2 MB, and how much of it can depends
  on how fragmented memory is. xe's compact tables of 64 KB entries are not used.
- A mapping or unmapping that covers part of a larger leaf splits it into a table of its pieces,
  and one that covers part of a hinted 64 KB run takes the hint off the rest of it.
- Mapping needs no invalidation: a job in a VM with scratch pages invalidates the engine's
  translations in its ring commands first, as xe does for such VMs, and one in another VM does so
  after the VM was mapped since that context's last job.
- Unmapping waits for the jobs the VM's contexts had queued, empties the entries, and has both
  GuCs invalidate that range of the VM's translations (`TLB_INVALIDATION`, page-selective by
  ASID, rounded out as xe rounds it), widened to any leaf it split and any 64 KB run it broke,
  waiting for their answers; only then may the memory go. Tables it left empty come out of the
  tree, and are freed once both GuCs answered, or else kept until the VM goes. ASIDs are not
  reused.
- A fault the GuC reports (`REPORT_PAGE_FAULT_REQ_DESC`) is logged with its engine, address,
  access and VM, and answered as one the driver does not service, since no VM is in fault mode:
  the engine then raises a memory error for the context, which the GuC resets, as xe's reply does.
  Unanswered, the context would wait until its preemption timeout.

After both GTs, the log shows "GPU: VM 1's page tables took writes from rcs0, bcs0, bcs8,
ccs0, vcs0, vecs0, dropped those to nothing, followed its buffer's move, and split a 2 MB
page": every engine wrote through the page tables to a buffer at 32 GB, and to a range mapped
to nothing and an unmapped one without faulting, then the buffer was unmapped and mapped near the
top of the space, and a write to its old address did not reach it. Then a 2 MB buffer mapped as
one 2 MB entry took writes at both ends, and once a page was unmapped from its middle, a write
there was dropped while those to the pages either side of it landed.

Messages over the registers wait for the answer as `xe_guc_mmio_send_recv` does, including the
GuC's busy and retry answers. Requests over the command transport carry a fence their answer
repeats; the GuC's interrupt has its messages read, and a request whose answer is overdue (a
second) has them read anyway, logging whether the answer had arrived without an interrupt.

An invalidation, of a VM's translations or the GGTT's, is answered by a message of its own that
repeats its sequence number. The GuC gives the hardware about a millisecond to finish one, and drops
one that takes longer without telling the driver (a comment in i915's `guc_send_invalidate_tlb` says
so), then goes on with the next. So the driver waits for each one's own answer, never taking a later
one's for it. After 100 ms without it, the driver reads the messages in case an interrupt was lost,
and then sends the invalidation again, up to ten times in a second. The log says "the GuC dropped
invalidation ..." with how long it took in the end. On the laptop the GuC left one unanswered while
the driver checked its page tables at start, on 2026-12-06 and 2026-12-27, though it was told of its
requests again. A check that fails leaves that boot without a GPU
([when the GPU does not start](../../services/windows.md#backends)).

### The xe native context

[native.cpp](native.cpp) is the driver's backend of the [GPU service library](../gpuservice/README.md):
the device is also `gpu/N` (its manifest `presents` `gpu`), and a client's context speaks the
[xe native context](../gpu.md#the-intel-native-context), for which the driver plays xe's part.

- Queries are answered from what the driver read of the GTs ([queries.cpp](queries.cpp)). The host
  test checks GT_LIST, ENGINES and GT_TOPOLOGY against xe's answers on the laptop byte for byte,
  and CONFIG against xe's values. ENGINE_CYCLES reads the engine's timestamp register between two
  reads of the clock asked for.
- A buffer is pages of system memory charged to the client and mapped write-back, whichever CPU
  caching it asked for; mappings refuse the PAT indices the GPU does not snoop through, so the
  processor's caches stay coherent. One made with `DRM_XE_GEM_CREATE_FLAG_NO_COMPRESSION` is
  never mapped or shown compressed. A context may hold half the machine's memory, which is also
  the aperture the service reports.
- A VM is one of the driver's [VMs](#page-tables), with an ASID of its own. A mapping holds its
  buffer's memory until it is unmapped, so a buffer released while mapped lasts until then.
- An exec queue is a [queue](#submission) in its VM on the first engine its placements name that
  clients are offered, which is every engine but bcs8: xe keeps the last copy engine for migrating
  pages on a fault. Its GuC priority is the one xe gives the DRM priority asked for; a client may
  ask for normal at most, the display for high. A queue of the bind class runs nothing: its binds
  are done when answered.
- Queues take timelines from 1 to 62, the lowest free; 63 is presenting's. A job completes on its
  timeline once its finishing sequence number has passed, which the driver checks after each of the GPU's
  interrupts. A queue that hung or faulted ([Hangs](#hangs)) is banned, in the shared header as
  well, and its context is lost. A job submitted while a GT is being reset waits until it is back.
- Destroying a queue, or closing its context, waits up to 5 seconds for its jobs before the GuC
  forgets its context. Closing then takes down the VMs and the buffers no other context holds.

Before serving it, the driver sets up [compression](#compression), then runs a context through
the backend as a client would: it queries
the engines, makes a VM and two buffers and binds them, runs a batch on rcs0 and one on vcs0 that
each store a value through the VM, reads the values back, and closes the context. The log shows
"GPU: an xe native context ran batches on rcs0 and vcs0 through VM 1, as a client would (N bytes
of engines)", then "GPU: serving the xe native context; each client's context may hold N MB of
system memory." A failure names the step or the value a batch stored, and the GPU is not served.

### Compression

From Xe2 the GPU compresses through the PAT rather than through a surface's own metadata: memory
mapped with a compressed PAT index is written compressed, block by block, and the state of each
512 bytes is a byte of flat CCS, memory firmware sets aside, which the hardware finds from the
memory's physical address. The display decompresses a plane that asks it to, so a compressed
buffer can be shown as it is.

- **The index.** Mesa's tables bind compressed memory at PAT index 9, or 11 for scan-out, neither
  coherent, which needs memory the processor maps write-combining. The driver maps every buffer
  write-back, so it offers 16 instead (`XE_CACHE_WB_COMPRESSION`: write-back, coherent one way,
  compressed), which graphics 30 has given the one-way coherence the GT's setup turns on. The
  capset names it (`compressed_pat`), and the Mesa port binds compressed memory there in place of
  9 and 11 ([ANV](../../ports/mesa/README.md#anv)), as Intel's media driver does the memory
  gmmlib compresses ([Memory](../../ports/media-driver/README.md#memory)); where the capset
  names none, neither compresses anything.
- **Clearing.** Flat CCS outlives a page's owner, and the state a page's last owner left would
  decompress what its new owner wrote into something else. So a buffer's metadata is cleared
  before its first compressed mapping, or before it is first shown compressed if no mapping did
  it. [ccs.cpp](ccs.cpp) maps the buffer in a VM of the driver's with scratch pages, at PAT index
  12 (compressed and uncached, as `xe_migrate_clear` maps what it clears), and bcs0 copies zeros to
  each 1024 pages' metadata with `XY_CTRL_SURF_COPY_BLT`, read directly from an unmapped address
  whose scratch reads zeros, then flushes it (`MI_FLUSH_DW` with `MI_FLUSH_DW_CCS`). One buffer is
  cleared at a time, and the mapping is made once the copy has finished. Cleared, every block
  reads as it is stored, so what the buffer already held is unchanged. xe clears every buffer's
  metadata when it makes it; clearing at first compressed use spares the buffers Mesa never
  compresses, which it makes with `DRM_XE_GEM_CREATE_FLAG_NO_COMPRESSION` since CONFIG reports
  `DRM_XE_QUERY_CONFIG_FLAG_HAS_NO_COMPRESSION_HINT`.
- **Starting.** After the VM check the driver reads whether firmware set flat CCS up
  (`XE2_FLAT_CCS_BASE_RANGE_LOWER`, as `probe_has_flat_ccs` reads it), makes the queue, and
  clears a 64 KB buffer of its own holding a pattern, checking the pattern is unchanged: the log
  shows "GPU: flat CCS is set up; clients may compress. Clearing a 64 KB buffer's took N us."
  Where a step fails, or `intelgpu.compression=0` is on the command line, nothing is compressed:
  the capset names no index, compressed mappings are refused, CONFIG has no hint, and only
  uncompressed Tile4 is offered for presenting.
- A clear that does not finish within a second leaves its mapping in the driver's VM, and every
  later clear fails, so a compressed mapping of memory not cleared before fails with `EIO`.

### Presenting from the GPU

`Display.accelerator` returns a channel to the same service, its contexts
charged to the display's caller, and what is made or adopted through it can be presented on the
display's outputs ([GPU devices](../gpu.md#gpu-devices)). [native.cpp](native.cpp)'s `present` takes a
buffer that fills the output's mode, in B8G8R8A8 or B8G8R8X8 (scanned out as XRGB8888, the alpha
ignored) or A2R10G10B10 (XRGB2101010), with rows of at most 128 KB, and not private to a VM, in
one of three layouts. `presentModifiers` offers the first two, which Mesa's swapchains choose over
linear:

- Compressed Tile4 (`I915_FORMAT_MOD_4_TILED_LNL_CCS`), offered first where the driver offers
  [compression](#compression): laid out as Tile4, its metadata in flat CCS rather than in a plane
  of the buffer. The plane decompresses it as it reads (PLANE_CTL's render decompression), with
  Tile4's watermarks, as xe programs it. Its memory must allow compression, and its flat CCS is
  cleared first if no compressed mapping has cleared it, so what was written to it uncompressed
  shows as it is.
- Tile4 (`I915_FORMAT_MOD_4_TILED`): rows a multiple of a tile's 128 bytes, starting on a 4 KB
  tile in the buffer, which holds the rows rounded up to whole 32-row tiles.
- Linear: rows a multiple of 64 bytes, starting a multiple of 256 KB into the buffer, as i915
  aligns linear scan-out.

Anything else is refused. The display does not snoop the processor's caches, which a client's
write-back mapping of the buffer may leave pixels in, so what is presented must have been drawn by
the GPU, whose caches the end of each submission writes back.

The first time a linear buffer is presented it is mapped into the GGTT, uncached as xe maps what
the display reads, 256 KB aligned, until its memory goes. A Tile4 buffer, compressed or not, is
read through a display page table instead, as display 30 reads every tiled surface: a table of
GGTT-style entries, one for each tile, uncached, which the plane's address names by the table's
own GGTT address, 2 MB aligned. The plane steps from one row of tiles to the next by the stride rounded up to a power of
two, at least 8 tiles, so each row's entries start that far apart, as Linux's remapped view lays
them out (`DisplayTable` in native.cpp). The buffer's memory keeps the table for the layout it was
last presented in. Presenting writes the plane's stride (in 64-byte units linear, in tiles
tiled), format, tiling, decompression and address, and the watermarks for the layout where it
changes, which the plane takes at the next vertical blank as it takes the driver's own flips. The
present completes on the context's timeline 63 once the plane's live address shows it. A present
waits for one in flight to land first. The plane's [present.h](present.h) interface holds
the buffer's memory while the plane may read it, until another flip has landed, so a client that
frees a shown buffer or exits frees nothing being scanned out. Closing a context whose buffer is
shown flips back to the driver's own surface, which shows what was last flushed through
`Output.flush`. While an output is blanked or put out a present is refused with `kNotReady`, and
lighting it from blank shows
the buffer last presented again; while the machine is suspended to idle one is held until waking
([Suspending](#suspending)). The log names the application and layout whenever either changes
from an output's last present: "GPU: output 0 shows Compositor's buffers, compressed Tile4."

### Watching the GPU

`Gpu.powerSample` ([gpu.capnp](../gpu.capnp)), which `Stats.gpus`, Activity and `gpupower watch`
read, gives the primary GT's frequency now (`MTL_MIRROR_TARGET_WP1`, zero while it sleeps) and
whether it is running rather than in C6. There is no fabric clock, and no busy percent: the GuC
keeps none the driver reads, so Activity counts the graphics ring's work instead.

Each engine is a ring, named by its class as the AMD driver names its own: "graphics ring" (rcs0),
"compute ring", "copy ring" and "copy ring 2" (bcs0 and bcs8), "video decode ring" and "video
enhancement ring". A ring's pending jobs are those its queues hold that have not finished, less
those of queues the GuC reset. The engine's queues are its ring's work, which the GuC switches
between ([submission.cpp](submission.cpp)'s `Submission::rings`):

- A job is counted when the driver sees its finishing sequence number, at the engine's interrupt
  or when sampled, as the context time it took: each job stores the context's timestamp
  (`RING_CTX_TIMESTAMP`, which counts at the reference clock only while the context runs) once its
  work is done and before its sequence number, and the difference from the queue's last counted
  job is its time. Time a job waited for the GuC to switch to it is not counted, nor time the GuC
  ran another context. The timestamp's low 32 bits are kept, so a context running more than 2^32
  ticks (224 s at 19.2 MHz) between two counts is undercounted.
- The engine is empty from the moment the driver counts its queues' last job to the next job
  submitted to any of them, by the application whose job was counted last and the one whose job
  ended the stretch. A queue's application is its client's, and the driver's own queues have none.

`Gpu.powerReport`, which `gpupower` prints, gives a line for each GT: whether it runs, its
frequency and fused range, how much of the time since the last report it slept (RC6 and MC6
residency, which wraps after about 92 minutes, so a longer gap says it is unknown) and what limits
its frequency (`GT0_PERF_LIMIT_REASONS` and the media GT's); then each ring holding jobs, and how
many contexts clients hold.

The device presents the [`sensors` class](../sensors.md) as well, which reports what limits each
GT's frequency. Their temperature is the processor package's
([kernel/package.md](../../kernel/package.md)).

### On the laptop

Both GTs come up this way on the laptop. After the display's lines the log shows: "GPU: graphics
30.03 revision 1, media 30.02 revision 0; device fd80 revision 1"; the GuC firmware 70.83.0; "GPU:
interrupts by MSI"; for GT0 the WOPCM locked at [6144K, 832K), "the GuC started in N ms at 2500
MHz", the hardware configuration's attributes (under Linux, 49 of them: `[1]=1 [70]=2 [71]=8 ...`,
in `intel-gpu-capture-20261130-085052/session/debugfs-gt0-hwconfig.txt`), the command transport
enabled, what it read of the GT ("graphics 30.03 stepping A1; DSS 3 geometry, 3 compute, 2 to a
group; L3 banks 3 on nodes 1; fuse4 00011231; engines rcs0, bcs0, bcs8, ccs0"), "set up with 4
engines" and the idle delays, the full load, "took its features and policies over the command
transport" with a count of interrupts above zero, and "SLPC runs" with its range; the same for GT1
at [5136K, 832K) and 1200 MHz without the table, with "engine fuses 00010001; engines vcs0, vecs0";
and "GPU: both GTs are set up and their GuCs manage their power". A failure names the step and, for
the GuC's start, its status decoded. With the GuC managing RC6, `battery --package` should show the
graphics energy counter move and idle power not rise.

Each GT's lines also include "recorded the default render, copy, compute contexts and gave them
to the GuC" (video decode and video enhancement on GT1), after the full load, and "engines ran a
batch through the GuC: rcs0 in 141 us, bcs0 in 85 us, ..." after SLPC (vcs0 and vecs0 took about
200 us on 2026-12-01). The xe native context's check passes there, with 168 bytes of engines, and
each context may hold 3888 MB (2026-12-02). ANV creates a device over it, and `vkinfo`'s checks
pass, including a sync file passed from one device's submission to another's (2026-12-02).
Compression's start logs "GPU: flat CCS is set up; clients may compress. Clearing a 64 KB
buffer's took 415 us.", and with compression offered the compositor on the GPU, `vkpresent`,
`vkwindow`, Quake3 and Chromium show what they should, the compositor presenting compressed Tile4
("GPU: the panel shows Compositor's buffers, compressed Tile4.", 2026-12-02). The HuC runs,
authenticated by the GuC, and vainfo succeeds with
[Intel's media driver](../../ports/media-driver/README.md) (2026-12-02).

## Limitations

- The driver resets an engine only through the GuC ([Hangs](#hangs)).
- The GSC's firmware is not loaded, so there is no protected content, HDCP or GSC engine for
  clients ([The HuC](#the-huc)).
- Suspending to RAM is refused: waking from it needs the engine's global state set up again (the
  DMC reloaded, the CD clock and DBUF checked), which the driver does not do, and the XPS 13
  never suspends that way.
- The core clock is firmware's or faster: with everything dark, it is not slowed as xe slows it.
- PSR and Panel Replay stay off, as Linux keeps them on this panel. Linux also keeps the link off
  between frames at fixed refresh (LOBF, with AUX-less ALPM), which is not built, so the link
  stays busy while the picture is still; the compositor runs the panel at
  [variable refresh](#variable-refresh), 30 Hz while still, wherever it can.
- Spread spectrum is off, as xe left it on the laptop.
- The panel's link is not tried at a slower rate if it fails to train twice; the panel stays dark.
- Monitors are lit up to 3840x2160, over a single-stream link: one display behind an MST hub or dock,
  no display stream compression, and no Thunderbolt tunnel.
