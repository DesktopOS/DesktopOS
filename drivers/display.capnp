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
  # How big the picture is and how far apart its rows are. The stride is given rather than assumed
  # from the width, because a device is free to want its rows aligned and a caller that computed
  # width * 4 would be writing diagonally when one did.
  #
  # Not fixed. A window somebody drags is a display that changes size, so the mode carries the
  # generation it belongs to and watch() is how a caller hears about the next one.
  mode @0 () -> (width :UInt32, height :UInt32, stride :UInt32, generation :UInt32);

  # The pixels. Little-endian 0xXXRRGGBB: blue in the lowest byte, and the top byte ignored.
  #
  # One pageset, mapped writable by whoever holds it. Every caller gets a handle to the same one --
  # there is one framebuffer and it is the device's -- so two programs mapping it are two programs
  # writing to one screen, which is a thing to be arbitrated above this and not here.
  #
  # Its size never changes, and is the largest mode the device will serve rather than the current
  # one. A handle already duplicated to a caller cannot be taken back, and a caller has already
  # mapped it -- so a resize moves the mode within this memory instead of replacing it. What that
  # costs is the memory between the two; what it buys is that a resize breaks nobody's mapping.
  frame @1 () -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64);

  # Says a rectangle of the framebuffer has changed and should be shown.
  #
  # Required rather than advisory: what is mapped is the driver's memory and not the device's
  # scanout, so a write nobody flushed is a write nobody sees. A rectangle rather than the whole
  # picture because a console scrolling a line should cost a line.
  #
  # Clipped to the mode rather than refused, so that a caller which rounded a rectangle outward is
  # not a caller that has to have got the arithmetic exactly right.
  flush @2 (x :UInt32, y :UInt32, width :UInt32, height :UInt32) -> ();

  # The next mode, whenever there is one. A fixed-mode driver can leave this pending indefinitely. Answered at once when `since` is not the generation the
  # display is on now, and left pending until it is -- so a caller passes back what it last saw and
  # cannot miss a change that happened while it was busy drawing.
  #
  # The generation rather than a subscription, because one display serves every caller through one
  # service: there is nowhere to keep "what this caller has seen" that is not the caller itself.
  watch @3 (since :UInt32) -> (width :UInt32, height :UInt32, stride :UInt32, generation :UInt32);

  # A channel speaking Gpu when the complete native accelerated path is available. CPU displays
  # and virtio devices without Venus, blob, context-init and host-visible-memory support answer
  # kNoCall. Callers retain frame() and flush() as an independent fallback.
  accelerator @4 () -> (gpu :UInt32 $Rpc.handle(channel));
}
