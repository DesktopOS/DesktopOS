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

  # Somebody asked for this window to go away -- by pressing close on the frame the compositor
  # draws around it, which is the only way there is.
  #
  # A request and not an order. The window is the client's until its channel closes, and what
  # closing means -- saving, asking somebody, refusing -- is the client's too; nothing here can
  # force one that does not answer, and naming that is better than pretending otherwise. Replayed after queue overflow.
  #
  # On this queue rather than on a call of its own because the queue is already what has happened
  # to a window, and a close that overtook the keys typed before it would be a close out of order.
  close     @8;

  # Queued input was lost. Clear held keys/buttons and transient interaction.
  # The next event restores the current window focus state.
  reset     @9;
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

# What kind of window this is, which decides where it goes and what is drawn around it.
#
# Not a property a window changes afterwards. Where a window is placed and whether it is inside the
# tiled layout are decided when it is made, and a window that moved between the three would have to
# be taken out of one arrangement and put into another while a client was drawing into it.
enum WindowRole {
  # One of the tiled application windows, with a compositor frame around it. The screen is a tree of
  # splits with one of these at every leaf; see services/windows.md.
  tiled @0;

  # The singleton undecorated desktop surface above the tiled area, which the first client to ask
  # for one claims. Its height starts at 36 logical units. See apps/shell/README.md.
  panel @1;

  # A client-positioned surface above everything else, with no frame around it: a menu, a dialog.
  #
  # Outside the layout, so it takes room from nothing and moves nothing. It is drawn last and
  # pointed at first, and where it goes is setGeometry's to say -- which is the whole difference
  # from the other two, whose place is the compositor's.
  overlay @2;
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
  #
  # `role` says which of the three kinds of window this is. kNoMemory is a second panel, or an
  # overlay past the bound on them.
  createWindow @0 (title :Text, role :WindowRole = tiled) -> (window :UInt32 $Rpc.handle(channel));

  # Asks every window to close, and says how many were asked.
  #
  # The same advisory close the frame's own button sends, sent to all of them at once: a request and
  # not an order, so a client that refuses keeps its window and the count says nothing about what
  # happened afterwards. What acts on the refusal is whoever asked; see services/power.md.
  #
  # Here rather than a caller opening every window, because a window channel is its client's and
  # nothing else ever holds one.
  closeAll @1 () -> (windows :UInt32);
}

interface Window {
  # Returns logical size and scale in 120ths (120 = 1.0, 180 = 1.5).
  # Answers immediately if `since` differs from the current generation; otherwise
  # waits for a change. Pass the last received generation to avoid missed updates.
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

  # Disposes of a buffer. Returns kNotReady while displayed or referenced by an
  # outstanding commit, and kNotFound for an unknown buffer.
  release @2 (buffer :UInt32) -> ();

  # Submit buffer, rendered scale, configuration generation and damage atomically.
  # The scale can differ from the configured scale. Stale generations and zero scale
  # return kInvalid without changing the scene. An overlapping commit returns kNotReady.
  # The reply follows presentation work and names buffers no longer being read.
  # Reuse released buffers for tear-free rendering.
  #
  # Recommitting the current buffer is allowed and releases nothing. Clients using
  # this raw protocol must not modify displayed buffers if they require safe ownership.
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

  # Where this overlay goes, in logical units, and where the compositor put it.
  #
  # A method rather than an argument to createWindow, because an overlay's size is what its content
  # measures to and a client cannot measure anything before `configure` has told it the scale.
  #
  # The answer is what was granted rather than what was asked for: the rectangle is held inside the
  # output, and one larger than the screen is shrunk rather than refused -- a menu that would not
  # fit is still a menu, and a client that had to do the arithmetic would be doing it against a
  # screen size it learned a moment ago. A granted rectangle changes the configuration generation,
  # so the client learns its new content size through `configure` like any other change.
  #
  # kNoCall for a window that is not an overlay: a tiled window's place is the layout's and the
  # panel's is the reservation's, and neither is a client's to choose.
  setGeometry @5 (x :Int32, y :Int32, width :UInt32, height :UInt32)
      -> (x :Int32, y :Int32, width :UInt32, height :UInt32);

  # The cursor shown while the pointer is over this window's content, by name: "text" over
  # something to type in, "busy" while the window cannot answer. The names are the icons in the
  # compositor's Cursors set, icons/cursors.json, and an empty name is the default arrow.
  #
  # A name rather than a picture, so that every window's cursors are the system's and follow its
  # theme, and so that nothing crosses the channel but a word. kNotFound for a name the set does not
  # hold, which leaves the previous cursor in place.
  #
  # Only the content: over the frame the compositor draws, the cursor is the frame's -- a resize
  # arrow on an edge that moves, the arrow elsewhere.
  setCursor @6 (name :Text) -> ();
}
