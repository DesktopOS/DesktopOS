@0x8dae1c1ad9403dd8;

using Rpc = import "/base/rpc/desktop.capnp";
using Keys = import "/keyboard.capnp";
using Pointers = import "/pointer.capnp";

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

# What a window is told about the keyboard and the pointer.
enum InputKind {
  # A key went down, came up, or repeated. Sent to whichever window is being typed at.
  key       @0;

  # The pointer moved inside this window.
  motion    @1;

  # A pointer button went down or came up, where the pointer was when it did.
  button    @2;

  # The wheel turned.
  scroll    @3;

  # The pointer came into this window, or left it. A window is told where the pointer entered,
  # because otherwise its first news of the position would be the first move after it.
  enter     @4;
  leave     @5;

  # This window started or stopped being the one that is typed at. Which window that is, is the
  # compositor's decision and not a thing a client asks for.
  focused   @6;
  unfocused @7;

  # This window has been closed -- by somebody pressing close on the frame the compositor draws
  # around it, which is the only way there is.
  #
  # Said rather than asked. The window is gone by the time a client reads this, and every call on
  # it fails from here; what the client still gets is the chance to shut down knowing why rather
  # than finding out from an error. A client that could refuse is a client the compositor would
  # have to be able to outlast, and that needs a way to know a client has stopped answering, which
  # this system does not have yet.
  #
  # On this queue rather than on a call of its own because the queue is already what has happened
  # to a window, and a close that overtook the keys typed before it would be a close out of order.
  close     @8;
}

# One of them.
#
# Flat rather than a union, exactly as PointerEvent is: what a caller does with one of these is
# switch on the kind and read two fields, and a union would make that a longer way of writing the
# same thing.
struct InputEvent {
  kind @0 :InputKind;

  # Where the pointer is, in this window's own logical units. Logical rather than the buffer's
  # pixels, because a client lays itself out in the units `configure` gave it and hit-testing is
  # against that layout. Damage is the other way round for the opposite reason: it describes memory.
  #
  # Nothing below a logical unit is carried, so at a scale of 2.0 two neighbouring pixels are one
  # position. A fixed-point coordinate is what would fix that, and nothing needs it yet.
  x @1 :Int32;
  y @2 :Int32;

  # Meaningful for `key`. The enums are drivers/keyboard.capnp's own rather than a second spelling
  # of them: a key is the same thing whether a driver reports it or a window receives it.
  key @3 :Keys.Key;
  keyAction @4 :Keys.KeyAction;

  # And for `button`, from drivers/pointer.capnp for the same reason.
  button @5 :Pointers.Button;
  buttonAction @6 :Pointers.ButtonAction;

  # And for `scroll`. Detents, positive away from the user and to the right.
  scrollVertical @7 :Int32;
  scrollHorizontal @8 :Int32;
}

# What owns the display and decides what the screen is made of. See services/windows.md.
interface Compositor {
  # A window, which is one program's rectangle of the screen. It exists from here and is visible
  # from its first commit; there is no map call, because a window with nothing in it has nothing to
  # show and a message saying so would be one the compositor could act on too early.
  #
  # A channel of its own, so that closing it destroys the window and so that a program may hold
  # more than one. The title is what the compositor writes in the caption of the frame it draws
  # around the window; the client never sees that frame and is never told there is one.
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

  # What has happened to this window since it last asked.
  #
  # Reads consume one queue in the order things happened and remain pending while it is empty, which
  # is the shape Keyboard.read and Stream.read already have. A window that never asks is a window
  # whose events are dropped once the queue is full rather than a compositor that stops: input is
  # like a log line in that respect, and unlike a frame.
  #
  # There is no way to ask for only some of them. A window that wanted the pointer and not the
  # keyboard would still have to know when it lost the focus, and a subscription that carried that
  # much is the whole of this anyway.
  input @4 (count :UInt32) -> (events :List(InputEvent));
}
