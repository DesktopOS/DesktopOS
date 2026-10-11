@0xfb276ef26fbfc033;

using Rpc = import "/base/rpc/desktop.capnp";

# A rectangle of the framebuffer, in pixels.
#
# Clipped to the mode rather than rejected, so a caller that rounded outward need not be exact.
struct DisplayRectangle {
  x @0 :UInt32;
  y @1 :UInt32;
  width @2 :UInt32;
  height @3 :UInt32;
}

# The display device class.
#
# CPU presentation through a shared RAM pageset and damaged rectangles. Pixel data does not
# cross the RPC channel. Drivers retain private ownership of hardware scanout storage.
#
# The Compositor draws windows, decorations and the cursor into this framebuffer and flushes
# damaged regions. The display interface supplies storage and presentation, not drawing operations.
interface Display {
  # The picture's size and row pitch. The stride is reported rather than derived from the width,
  # since a device may align rows, and a caller computing width * 4 would then write diagonally.
  #
  # The mode can change: a resizable host window is a display that changes size, so the mode carries
  # its generation and watch() reports the next one.
  mode @0 () -> (width :UInt32, height :UInt32, stride :UInt32, generation :UInt32);

  # The pixels, in little-endian 0xXXRRGGBB: blue in the lowest byte, top byte ignored.
  #
  # One pageset, mapped writable by its holder. Every caller gets a handle to the same one (there is
  # one framebuffer, owned by the device), so two programs mapping it write to one screen;
  # arbitrating that is a job for a layer above.
  #
  # Its size, which objectInfo reports, never changes and is the largest supported mode, not the
  # current one. A handle given to a caller cannot be revoked and may already be mapped, so a resize
  # moves the mode within this memory rather than replacing it, trading the unused memory for never
  # breaking a mapping.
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

  # A channel speaking Gpu when the complete native accelerated path is available. CPU displays
  # and virtio devices without Venus, blob, context-init and host-visible-memory support answer
  # kNoCall. Callers retain frame() and flush() as an independent fallback.
  #
  # The same GPU is also the gpu device this display presents, which programs that only draw
  # open instead. Only resources made or adopted through this channel can be presented on the
  # screen; see drivers/gpu.md.
  accelerator @4 () -> (gpu :UInt32 $Rpc.handle(channel));

  # Turns the picture off or back on. Blanked, the screen shows black or no signal, whichever the
  # device can do; the framebuffer still accepts writes and flush still answers, but nothing flushed
  # reaches the screen. Unblanking shows the whole framebuffer as it is then, so a caller need not
  # flush what it drew in the meantime. Asking for the current state does nothing.
  #
  # Like the framebuffer, the state is the device's, not the caller's: one caller unblanks what
  # another blanked. The compositor is the only caller that blanks, when the lid is closed or
  # input has stopped for as long as the display settings say.
  #
  # A display with a backlight it controls switches it off while blanked and back on at its
  # brightness after; others leave the backlight on.
  blank @5 (blanked :Bool) -> ();

  # What the screen shows, so a caller drawing on it learns another has taken it or given it back.
  # `framebuffer` says whether it shows the framebuffer, rather than a GPU image a GPU context
  # presented. `flushedHere` says whether the framebuffer was last flushed through this connection:
  # false while an image is shown, and for the framebuffer as firmware left it or as it shows again
  # when an image goes away.
  #
  # `generation` changes whenever the screen changes between the framebuffer and a GPU image,
  # between two GPU contexts' images, or to the framebuffer flushed through another connection than
  # last flushed it. So a caller's own flushes, and one context's successive images, change nothing.
  # Replies at once when `since` differs from the current generation, and otherwise waits for a
  # change, as watch does.
  showing @6 (since :UInt32) -> (generation :UInt32, framebuffer :Bool, flushedHere :Bool);

  # The backlight's brightness, from 0, the dimmest the panel stays lit at, to 65535, its brightest.
  # Zero does not turn the backlight off; blank does. The steps are the device's own, not what the
  # eye sees as even: see the driver for how a level becomes light.
  #
  # Like blanking, the brightness is the device's, and the last caller to set it wins. A display
  # with no backlight it controls answers kNoCall to both.
  brightness @7 () -> (level :UInt16);

  # Sets the brightness, shown at once unless the display is blanked, when it is shown on
  # unblanking. The compositor owns the brightness and is what sets it; other programs go through
  # Compositor.setBrightness, so the setting and the panel agree. See services/windows.md.
  setBrightness @8 (level :UInt16) -> ();
}
