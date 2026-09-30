@0xfb276ef26fbfc033;

using Rpc = import "/base/rpc/desktop.capnp";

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
  # Its size never changes and is the largest supported mode, not the current one. A handle given to
  # a caller cannot be revoked and may already be mapped, so a resize moves the mode within this
  # memory rather than replacing it, trading the unused memory for never breaking a mapping.
  frame @1 () -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64);

  # Reports that a rectangle of the framebuffer changed and should be shown.
  #
  # Required, not advisory: the mapping is the driver's memory, not the device's scanout, so an
  # unflushed write is never seen. A rectangle rather than the whole picture, so scrolling one line
  # costs one line.
  #
  # Clipped to the mode rather than rejected, so a caller that rounded outward need not be exact.
  flush @2 (x :UInt32, y :UInt32, width :UInt32, height :UInt32) -> ();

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
  accelerator @4 () -> (gpu :UInt32 $Rpc.handle(channel));

  # Turns the picture off or back on. Blanked, the screen shows black or no signal, whichever the
  # device can do; the framebuffer still accepts writes and flush still answers, but nothing flushed
  # reaches the screen. Unblanking shows the whole framebuffer as it is then, so a caller need not
  # flush what it drew in the meantime. Asking for the current state does nothing.
  #
  # Like the framebuffer, the state is the device's, not the caller's: one caller unblanks what
  # another blanked. The compositor is the only caller that blanks, when input has stopped for as
  # long as the display settings say.
  #
  # This stops scanout, not the panel: a laptop's backlight stays on until something that can
  # control it exists. See drivers/firmwarefb/README.md.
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
}
