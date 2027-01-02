@0xfb276ef26fbfc033;

using Rpc = import "/base/rpc/desktop.capnp";

# A rectangle of an output's framebuffer, in pixels.
#
# Clipped to the mode rather than rejected, so a caller that rounded outward need not be exact.
struct DisplayRectangle {
  x @0 :UInt32;
  y @1 :UInt32;
  width @2 :UInt32;
  height @3 :UInt32;
}

# A picture an output can show: its size in pixels, and how many times a second it is shown, in
# thousandths of a hertz, or zero where the device has no refresh rate, as a virtual display has
# none.
#
# Subsampled where its color is sent with less detail than its brightness, as YCbCr 4:2:2 sends
# half as many color samples across, since the link to the display would not carry it whole. It
# describes the mode and does not tell modes apart: Display.configure names a mode by its size and
# refresh rate.
struct OutputMode {
  width @0 :UInt32;
  height @1 :UInt32;
  refreshMillihertz @2 :UInt32;
  subsampled @3 :Bool;

  # Variable refresh: each frame shown as soon as it is flushed or presented, rather than at the next
  # of a fixed cadence, down to this refresh rate, in thousandths of a hertz, when nothing new comes,
  # and up to refreshMillihertz. Zero where the mode's refresh is fixed. In OutputInfo.modes it is
  # what the mode offers, which the display and its driver must both take; in OutputInfo.mode it
  # is nonzero while the output is lit with variable refresh; in OutputSetting.mode it asks for
  # variable refresh, and must be what the mode offers.
  minimumRefreshMillihertz @4 :UInt32;

  # HDR: the display takes the picture as HDR10, each number a luminance on SMPTE ST 2084's curve
  # (PQ) and its color in BT.2020's primaries, rather than as a share of its own white. In
  # OutputInfo.modes it says the mode offers it, which the display, its link and its driver must all
  # take; in OutputInfo.mode it says the output is lit with it; in OutputSetting.mode it asks for it,
  # and the mode must offer it. The display is told the brightest it is sent from its own EDID. See
  # services/color.md, HDR displays.
  hdr @5 :Bool;
}

# One output of a display engine: a connector, and the display plugged into it, if any.
struct OutputInfo {
  # Fixed for the connector's life, which is the driver's, so a caller names the output by it with
  # Display.output and Display.configure. Not a position: outputs need not be numbered from zero or
  # without gaps.
  identifier @0 :UInt32;

  # A name for the connector a person can read, such as "eDP" or "Virtual 2", unique among the
  # display's outputs. With the identifier it tells apart two displays whose EDIDs carry no serial
  # number.
  connector @1 :Text;

  # A display that is part of the machine, as a laptop's panel is.
  builtIn @2 :Bool;

  # Whether a display is plugged in, or, for a virtual output, shown by the host.
  connected @3 :Bool;

  # The connected display's EDID, its base block and any extensions as it gave them, or empty when
  # nothing is connected or the display gave none. See <display/edid.h>.
  edid @4 :Data;

  # What Display.configure can light the output at, the display's preferred mode first. Empty when
  # nothing is connected.
  modes @5 :List(OutputMode);

  # Whether the output shows a picture, and the mode it shows it at. An unlit output's mode is
  # zero.
  lit @6 :Bool;
  mode @7 :OutputMode;

  # Whether the output is a window on a host, as a virtual machine's display is, so its EDID
  # describes no display: its colors are what the host makes of sRGB, and its size is not known. See
  # services/color.md and services/windows.md, Coordinates and scaling.
  emulated @8 :Bool;

  # Whether its display engine converts what it shows, so Output.setColor takes a transform.
  colorTransform @9 :Bool;

  # Where a camera in the display is, in the pixels of its modes, from the first row down: nothing
  # drawn there is seen. Empty for a display without one. The rows beside it are part of the modes.
  # A GPU image presented without them (GpuResource.present) is shown below them, and they are
  # black.
  camera @10 :DisplayRectangle;
}

# A transfer function a display engine applies: none, sRGB's (IEC 61966-2-1), decoding it to linear
# light before the matrix and encoding linear light with it after, a table, or one of the two an
# output in HDR converts with. An engine that does not take a curve for a stage answers kInvalid.
struct ColorCurve {
  union {
    identity @0 :Void;
    srgb @1 :Void;

    # What each channel's value from 0 to 1 becomes, at evenly spaced points from 0 to 1: red's,
    # then green's, then blue's, each from 2 to 4096 points, each a fraction of one in sixteen bits.
    # As a regamma, it encodes for a display whose own response a profile measured, with its
    # calibration curves.
    table @2 :List(UInt16);

    # As a degamma, sRGB's curve carried on past one to this many times ordinary white, from 1 to
    # 128, scaled so that one is decoded to one: what an output in HDR composes in. See
    # <display/color.h>, headroomDecode.
    extendedSrgb @3 :Float32;

    # As a regamma, SMPTE ST 2084's curve (PQ), one encoded as this many cd/m², from 1 to 10000.
    pq @4 :Float32;
  }
}

# How a display engine converts what an output shows on its way to the display: what the picture's
# numbers are decoded with, a matrix across the three linear values, and what the result is encoded
# with, as KMS's DEGAMMA_LUT, CTM and GAMMA_LUT are. Values outside what the display shows are
# clipped. See services/color.md, The display engine.
struct ColorTransform {
  degamma @0 :ColorCurve;

  # Row by row, each row's three coefficients and then its offset, which a red, green and blue
  # column is multiplied by: twelve numbers, each greater than -4 and less than 4, or none for the
  # identity.
  matrix @1 :List(Float32);

  regamma @2 :ColorCurve;
}

# What Display.configure is asked to make of one output.
struct OutputSetting {
  identifier @0 :UInt32;

  # Lit at `mode`, which must be one of the output's modes; a refresh rate of zero takes the first of
  # the modes with that size. A minimum refresh rate asks for variable refresh, which that mode must
  # offer, and zero for fixed; `hdr` asks for HDR, which it must offer too. Unlit, `mode` is ignored.
  lit @1 :Bool;
  mode @2 :OutputMode;

  # How the engine converts the picture from the first frame in this mode, as Output.setColor sets
  # it, for an output whose engine converts what it shows. Absent leaves the output's transform as it
  # is. Going between HDR and not needs it, or the display would show frames encoded for the other.
  transform @3 :ColorTransform;
}

# The display device class: a display engine and its outputs.
#
# A driver serves one per engine, `display/0` for the first. What an output shows, and the calls
# that draw it, are on its own channel, Output, which Display.output gives. The display decides
# what can be lit together, since its outputs share the engine's pipes, clocks and memory
# bandwidth; which outputs are lit, and at what mode, is the caller's to decide. See
# services/displays.md for how the compositor uses this.
interface Display {
  # Every output, in identifier order, and a generation that changes whenever any of what they
  # describe does: a display plugged in or taken away, a new EDID, a mode lit or put out, or a
  # mode a virtual display's host gave. Replies at once when `since` differs from the current
  # generation, and otherwise waits for a change, as Output.watch does.
  #
  # A display that goes away puts its output out: an output is lit only while connected. Lighting it
  # again when a display comes back is the caller's decision.
  outputs @0 (since :UInt32) -> (generation :UInt32, outputs :List(OutputInfo));

  # A channel speaking Output for one output, lit or not. kInvalid for an identifier the display does
  # not have. Every channel to an output reaches the same screen.
  output @1 (identifier :UInt32) -> (output :UInt32 $Rpc.handle(channel));

  # Lights, changes or puts out the outputs named, all of them or, on a failure, none: kInvalid for
  # an output the display does not have, one named twice, a mode the output does not offer, variable
  # refresh or HDR the mode does not offer, a transform Output.setColor would refuse, or lighting an
  # output with nothing connected; kOutOfBounds for a combination the engine cannot drive at once;
  # kNoCall for a change the driver cannot make at all, as the firmware framebuffer
  # can neither put its output out nor change its mode. Outputs not named stay as they are, and
  # naming an output as it is changes nothing.
  configure @2 (outputs :List(OutputSetting)) -> ();

  # A channel speaking Gpu when the complete native accelerated path is available. CPU displays
  # and virtio devices without Venus, blob, context-init and host-visible-memory support answer
  # kNoCall. Callers retain Output.frame and Output.flush as an independent fallback.
  #
  # The same GPU is also the gpu device this display presents, which programs that only draw
  # open instead. Where the GPU has a driver of its own, as on a Mac, this only adopts and presents
  # that driver's resources. Only resources made or adopted through this channel can be presented on the
  # display's outputs, each named by GpuResource.present; see drivers/gpu.md.
  accelerator @3 () -> (gpu :UInt32 $Rpc.handle(channel) $Rpc.speaks("Gpu"));
}

# One output: CPU presentation through a shared RAM pageset and damaged rectangles. Pixel data does
# not cross the RPC channel. Drivers retain private ownership of hardware scanout storage.
#
# The Compositor draws windows, decorations and the cursor into this framebuffer and flushes
# damaged regions, and moves the cursor to the display engine where it has one, so a pointer moving
# costs no drawing. The output supplies storage and presentation, not drawing operations.
#
# An unlit output keeps its framebuffer, which still accepts writes, and its mode is zero by zero;
# flush answers and shows nothing, as while blanked. An output its driver cannot light at all has no
# framebuffer, and frame answers kNoCall.
interface Output {
  # The picture's size and row pitch. The stride is reported rather than derived from the width,
  # since a device may align rows, and a caller computing width * 4 would then write diagonally.
  #
  # The mode can change: a resizable host window is a display that changes size, and an output is
  # lit and put out. So the mode carries its generation and watch() reports the next one.
  mode @0 () -> (width :UInt32, height :UInt32, stride :UInt32, generation :UInt32);

  # The pixels, in little-endian 0xXXRRGGBB: blue in the lowest byte, top byte ignored.
  #
  # One pageset, mapped writable by its holder. Every caller gets a handle to the same one (there is
  # one framebuffer per output, owned by the device), so two programs mapping it write to one
  # screen; arbitrating that is a job for a layer above.
  #
  # Its size, which objectInfo reports, never changes and is the largest supported mode, not the
  # current one. A handle given to a caller cannot be revoked and may already be mapped, so a mode
  # change moves the mode within this memory rather than replacing it, trading the unused memory for
  # never breaking a mapping. For the same reason an output keeps it while unlit and while nothing
  # is connected.
  frame @1 () -> (pages :UInt32 $Rpc.handle(pageset));

  # Reports that rectangles of the framebuffer changed and should be shown.
  #
  # Required, not advisory: the mapping is the driver's memory, not the device's scanout, so an
  # unflushed write is never seen. Rectangles rather than the whole picture, so scrolling one line
  # costs one line.
  #
  # A list, so a caller presents a frame's rectangles in one round trip, and the driver can show
  # them as one update where its device allows: copied or transferred first, then shown. Answered
  # once all of them are; a failure reports nothing about which reached the screen, so the caller
  # treats every rectangle as not shown. An empty list shows nothing.
  flush @2 (rectangles :List(DisplayRectangle)) -> ();

  # The next mode. Replies immediately when `since` differs from the current generation, otherwise
  # waits until it changes, so a caller passing back what it last saw cannot miss a change made
  # while it was drawing. A fixed-mode driver may never reply.
  #
  # A generation rather than a subscription, since one service instance serves every caller and has
  # nowhere to record what each has seen.
  watch @3 (since :UInt32) -> (width :UInt32, height :UInt32, stride :UInt32, generation :UInt32);

  # Turns the picture off or back on. Blanked, the screen shows black or no signal, whichever the
  # device can do; the framebuffer still accepts writes and flush still answers, but nothing flushed
  # reaches the screen. Unblanking shows the whole framebuffer as it is then, so a caller need not
  # flush what it drew in the meantime. Asking for the current state does nothing.
  #
  # Like the framebuffer, the state is the device's, not the caller's: one caller unblanks what
  # another blanked. The compositor is the only caller that blanks, when the lid is closed or
  # input has stopped for as long as the display settings say. Putting the output out ends it:
  # lit again, the output shows its picture.
  #
  # A display with a backlight it controls switches it off while blanked and back on at its
  # brightness after; others leave the backlight on.
  blank @4 (blanked :Bool) -> ();

  # What the screen shows, so a caller drawing on it learns another has taken it or given it back.
  # `framebuffer` says whether it shows the framebuffer, rather than a GPU image a GPU context
  # presented. `flushedHere` says whether the framebuffer was last flushed through this channel:
  # false while an image is shown, and for the framebuffer as firmware left it or as it shows again
  # when an image goes away.
  #
  # `generation` changes whenever the screen changes between the framebuffer and a GPU image,
  # between two GPU contexts' images, or to the framebuffer flushed through another channel than
  # last flushed it. So a caller's own flushes, and one context's successive images, change nothing.
  # Replies at once when `since` differs from the current generation, and otherwise waits for a
  # change, as watch does.
  showing @5 (since :UInt32) -> (generation :UInt32, framebuffer :Bool, flushedHere :Bool);

  # The backlight's brightness, from 0, the dimmest the panel stays lit at, to 65535, its brightest.
  # Zero does not turn the backlight off; blank does. The steps are the device's own, not what the
  # eye sees as even: see the driver for how a level becomes light.
  #
  # Like blanking, the brightness is the device's, and the last caller to set it wins. An output
  # with no backlight its display controls answers kNoCall to both.
  #
  # `dimmest` is the light at level 0 as a share of the light at 65535, where the light rises evenly
  # with the level between them, so a caller can work out the level that gives any light: above zero
  # and less than one. Zero where the driver does not know that of the panel.
  brightness @6 () -> (level :UInt16, dimmest :Float32);

  # Sets the brightness, shown at once unless the output is blanked, when it is shown on
  # unblanking. The compositor owns the brightness and is what sets it; other programs go through
  # Compositor.setBrightness, so the setting and the panel agree. See services/windows.md.
  setBrightness @7 (level :UInt16) -> ();

  # The picture the display draws over everything as a cursor, where it can: `width` by `height`
  # premultiplied pixels in little-endian 0xAARRGGBB, rows packed, the hot spot in its own pixels.
  # Shown only once moveCursor says so, and replaced at a vertical update, so a change does not
  # tear.
  #
  # kNoCall where the output draws no cursor, which leaves it to the caller, and kInvalid for a
  # picture too large for the display, of another byte count, with an empty side or a hot spot
  # outside it. Like blanking, the state is the device's and the compositor is the only caller,
  # and putting the output out ends it: lit again, it shows no cursor until given a picture.
  # See services/windows.md, Input.
  setCursor @8 (width :UInt32, height :UInt32, hotspotX :UInt32, hotspotY :UInt32, pixels :Data)
      -> ();

  # Where the cursor's hot spot is, in pixels, which may be off the screen, and whether it is shown.
  # kNoCall as for setCursor.
  moveCursor @9 (x :Int32, y :Int32, visible :Bool) -> ();

  # How the display engine converts the picture, and the cursor with it, from the next vertical
  # update until another call. The state is the device's and the compositor is the only caller;
  # it lasts while the output is blanked, put out or the machine sleeps, so the output lit again
  # converts as before. A transform with neither curve nor matrix converts nothing.
  #
  # kNoCall where the output's engine converts nothing (OutputInfo.colorTransform), and kInvalid
  # for a matrix of other than twelve numbers or none, or with a number out of range, or for a curve
  # the engine does not take where it is given.
  #
  # With `withPicture` the transform is held until the next picture is flushed to the output or
  # presented on it, and shown from the same vertical update, so that picture's numbers may mean
  # something else than the last one's. A cursor set or moved meanwhile is held with it, and another
  # transform takes its place, whether that asks to be held or not. An output that gives a
  # `dimmest` brightness takes it; another may answer kInvalid.
  setColor @10 (transform :ColorTransform, withPicture :Bool) -> ();
}
