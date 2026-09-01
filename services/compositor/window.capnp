@0x8dae1c1ad9403dd8;

using Rpc = import "/base/rpc/desktop.capnp";

# A rectangle of a buffer that changed, in that buffer's own pixels.
#
# Pixels rather than the logical units a window is measured in, because a rectangle in logical
# units has to be rounded outward by whoever receives it, and a rounded rectangle is either a copy
# of pixels nobody changed or a pixel left stale. The client knows which pixels it wrote.
#
# Clipped to the buffer rather than refused, so that a caller which rounded a rectangle outward is
# not a caller that has to have got the arithmetic exactly right.
struct Damage {
  x @0 :UInt32;
  y @1 :UInt32;
  width @2 :UInt32;
  height @3 :UInt32;
}

# What owns the display and decides what the screen is made of. See services/windows.md.
interface Compositor {
  # A window, which is one program's rectangle of the screen. It exists from here and is visible
  # from its first commit; there is no map call, because a window with nothing in it has nothing to
  # show and a message saying so would be one the compositor could act on too early.
  #
  # A channel of its own, so that closing it destroys the window and so that a program may hold
  # more than one. The title is for whoever draws a name; nothing here reads it.
  createWindow @0 (title :Text) -> (window :UInt32 $Rpc.handle(channel));
}

interface Window {
  # How big to be and how dense, and the next answer whenever that changes.
  #
  # The size is in logical units and the scale is in 120ths of one -- 120 is 1.0, 180 is 1.5, 240
  # is 2.0. A client multiplies the two to get pixels. A fraction rather than an integer because a
  # screen is whatever density it is; 120ths rather than a float because both sides do that
  # multiplication and have to reach the same integer.
  #
  # Answered at once when `since` is not the generation the window is on now, and left pending
  # until it is -- so a client passes back what it last drew for and cannot miss a change that
  # happened while it was drawing. This is the bargain Display.watch makes, one level up: there is
  # one compositor and many clients, so what a client has seen lives in the client.
  #
  # A window changes size because the screen did or because the layout did, and those are one event
  # here. A window that could tell them apart would be a window with an opinion about the layout.
  configure @0 (since :UInt32)
      -> (width :UInt32, height :UInt32, scale :UInt32, generation :UInt32);

  # Memory to draw into: `width` by `height` pixels, little-endian 0xXXRRGGBB as the display takes
  # them, mapped writable by whoever holds it.
  #
  # The compositor mints it rather than the client. A handle arriving on a channel carries its kind
  # and its rights and not its size, and there is no call to ask -- so a client-minted buffer is a
  # size the compositor would have to take on trust from the client that sent it. It also leaves
  # the compositor free to allocate somewhere it can one day scan out from directly.
  #
  # The stride is answered rather than assumed from the width, for the reason Display.mode answers
  # one: a caller that computed width * 4 would be writing diagonally the day an allocator wants
  # its rows aligned. `buffer` names it in every later call.
  acquire @1 (width :UInt32, height :UInt32)
      -> (buffer :UInt32, pages :UInt32 $Rpc.handle(pageset), size :UInt64, stride :UInt32);

  # Gives one back. Refused while it is the buffer on the screen, because what would replace it is
  # nothing.
  release @2 (buffer :UInt32) -> ();

  # Shows a frame.
  #
  # One message carries the whole of what a frame is -- which buffer, what scale it was drawn at,
  # which configuration it answers, and what changed in it -- because a frame that arrived in
  # several messages is a frame that can be shown half arrived. Nothing here is state left over
  # from the last commit.
  #
  # `scale` is what the client actually drew at and need not be what it was told: a client that
  # cannot render at 1.5 may render at 2.0 and be shrunk, which is worse than matching and better
  # than not being shown. `generation` says which configuration the buffer was drawn for, which is
  # what lets a resize keep showing the last good frame instead of showing a small picture in a
  # large window for one frame.
  #
  # Answered when the frame has reached the screen, and the answer names the buffers the compositor
  # has stopped reading. That makes one round trip do the work of three: it is the cue to draw the
  # next frame, it is the release that makes reuse safe, and it is the backpressure that stops a
  # client drawing faster than the screen can show. A client with two buffers draws into whichever
  # the last answer handed back.
  #
  # Committing the buffer already on the screen releases nothing and is not an error. It is a
  # client that keeps one buffer and draws into it -- which is what a terminal is. What it gives up
  # is that the compositor may be reading the buffer while it writes; what it saves is copying the
  # last frame forward every time one character changed.
  commit @3 (buffer :UInt32, scale :UInt32, generation :UInt32, damage :List(Damage))
      -> (released :List(UInt32));
}
