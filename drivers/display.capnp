@0xfb276ef26fbfc033;

using Rpc = import "/base/rpc/desktop.capnp";

# The display device class.
#
# A pageset and a rectangle. Writing to the screen is writing to memory, and flush says which part
# of it changed -- which is the same bargain File.map makes in services/files.md, for the same
# reason: the pixels should cross no channel.
#
# This is deliberately the whole of it. There is no drawing here, no text, no cursor and no
# ownership of what the picture means; a console renders glyphs into the memory this hands out, and
# a window system later would do the same thing with more of it. What a display is, is somewhere to
# put pixels and a way to say you have.
interface Display {
  # How big the picture is and how far apart its rows are. The stride is given rather than assumed
  # from the width, because a device is free to want its rows aligned and a caller that computed
  # width * 4 would be writing diagonally when one did.
  #
  # Fixed for the life of the device. A display that could be resized would have to say so through
  # an event, and there is nothing that resizes one.
  mode @0 () -> (width :UInt32, height :UInt32, stride :UInt32);

  # The pixels. Little-endian 0xXXRRGGBB: blue in the lowest byte, and the top byte ignored.
  #
  # One pageset, mapped writable by whoever holds it. Every caller gets a handle to the same one --
  # there is one framebuffer and it is the device's -- so two programs mapping it are two programs
  # writing to one screen, which is a thing to be arbitrated above this and not here.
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
}
