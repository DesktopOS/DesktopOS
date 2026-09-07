# What a window is here

A display is somewhere to put pixels and a way to say you have. That is the whole of
`drivers/display.capnp`, deliberately, and it says so: *"there is one framebuffer and it is the
device's -- so two programs mapping it are two programs writing to one screen, which is a thing to
be arbitrated above this and not here."*

This document is the thing above it.

Today the arbitration is that there is one program. The Console maps the framebuffer, paints glyphs
into it and is the terminal zsh runs on, and nothing else may draw because there is nowhere else to
draw. `services/output.md` named what that costs under "What is not here": *"More than one console.
One display, one console, one screen. Which window a program's output belongs to is a question that
needs windows."*

So: windows. A **compositor** owns the display, hands every program memory of its own to draw into,
and decides what the screen is made of. A **window** is one program's rectangle of that screen and
the agreement about how big it is, how dense it is, and when what is in it may be shown.

## The shape

```
  Compositor ---------> Display -------> VirtioGpu -------> QEMU window
   Scene    composites   one framebuffer  flush(rect)
   Layout   places       pageset
   Frame    decorates
   Seat     routes

     ^
     | Window: configure / acquire / commit / input
     |
   Console --> Stream --> zsh
   Test    --> a painted window
```

One process owns the display. Everything else asks it for memory and says when it has drawn into
it. The pixels cross no channel, which is the bargain `Display.frame` and `File.map` already make,
made once more one level up.

`Scene` and `Layout` are classes with no channel and no display in them, which is what makes every
rule in this document a test that runs on the build machine rather than something only a person at
a screen can check. `Input` and `Escape` are already separated from `Screen` for exactly this
reason.

## A window is measured in logical units

The single decision this design turns on.

A window's size is in **logical units**, and it is told a **scale** alongside them. The client
multiplies the two, allocates that many pixels, draws, and says what scale it drew at. A window
1280 by 960 at a scale of 2.0 is 2560 by 1920 pixels; the same window on a screen half as dense is
the same 1280 by 960 and half the pixels, and it is the same size to look at on both.

The alternative was to measure a window in pixels, and it is wrong in a way that is not recoverable
later: a program that laid itself out in pixels is a program that is half the size on the next
screen, and every one of them would have to be changed rather than the system.

**The scale is a fraction, not an integer.** It is carried in 120ths -- 120 is 1.0, 180 is 1.5, 240
is 2.0. Integer scale is the mistake every system that made it then spent a decade undoing: a
display is whatever density it is, 1.5 is an ordinary answer, and a system that can only say 1 or 2
has to render at 2 and shrink, which is soft, or render at 1 and enlarge, which is worse. Deciding
this now costs nothing and deciding it later costs every client.

**120ths rather than a floating-point number** because both sides multiply a logical size by the
scale and have to arrive at the same integer. A float that rounds differently in two processes is a
buffer whose size the compositor and the client disagree about. 120 divides 1.0, 1.25, 1.5, 1.75,
2.0, 2.5 and 3.0 exactly, which is every scale anybody ships.

**The client says what it drew at, and it need not be what it was told.** A client that cannot
render at 1.5 may render at 2.0 and let the compositor shrink it. That is worse and it is allowed,
because the alternative is a client that cannot be shown at all. When the two agree -- which is the
ordinary case, and the only case at first -- compositing is a copy and nothing is resampled.

The screen this starts on is QEMU's, 2560 by 1920, at a scale of 2.0. That makes the console's
window 1280 by 960 logical, and about a hundred and sixty columns of text. The model costs nothing
to adopt here because the system was already at 2x without knowing it.

**And the console follows it.** A cell is a physical size, not a number of pixels, so how many
pixels it takes is what the scale decides. The cell is Cascadia Code at fourteen logical units, and
the face is opened at that size through the scale when the window is configured: at 2.0 that is an
em of 28 pixels, an advance of 16 and a line of 33. At 1.5 the same screen holds more columns of
smaller cells, and the text is the same size to look at. That is what makes a fractional scale
something this system does rather than something its protocol merely allows.

There is no table of sizes to pick the nearest of any more. An outline is drawn at whatever size is
asked for, so the scale is arithmetic rather than a choice between three fonts -- which is also why
a scale nobody shipped a font for is no longer a slightly wrong picture. See `library/font`.

## The compositor mints the buffers

```capnp
acquire @1 (width :UInt32, height :UInt32)
    -> (buffer :UInt32, pages :UInt32 $Rpc.handle(pageset), size :UInt64, stride :UInt32);
release @2 (buffer :UInt32) -> ();
```

A client asks for memory and is given a pageset the compositor allocated, not one it made itself.

This is the same trade `Display.frame` makes one level down, and it is made for a reason the
handle layer forces. A handle arriving on a channel carries its type and its rights and **not its
size** -- `PagesetRef` says so: *"Zero for one adopted from a handle alone -- a handle that arrived
in a channel message says nothing about how large what it names is, and there is no call to ask."*
A client-minted buffer is therefore a size the compositor has to take on trust from the client that
sent it, checkable only by mapping it and hoping. A compositor-minted one is a size the compositor
knows because it chose it.

What it also buys is somewhere to go later: the compositor is free to allocate a buffer out of
memory it can one day point a scanout at, and a client that never chose where its pixels live never
has to be told they moved.

The stride is answered rather than assumed from the width, for the reason `Display.mode` answers
one: a caller that computed `width * 4` would be writing diagonally the day an allocator wants its
rows aligned.

## A frame is one message, and its answer is three things

```capnp
commit @3 (buffer :UInt32, scale :UInt32, generation :UInt32, damage :List(Rect))
    -> (released :List(UInt32));
```

**One message, because a frame that arrives in several can be shown half-arrived.** Which buffer,
what scale it was drawn at, which configuration it answers, and what changed in it are the whole of
what a frame is, and they are one call. Nothing here is state left over from the last commit, so
there is no combination of old and new that the compositor can be caught holding.

The `generation` is what makes a resize not flicker. It says which configuration this buffer was
drawn for. A compositor that is told the answer is stale knows the buffer is the wrong size before
it looks at it, and can keep showing the last good frame instead of showing a small picture in a
large window for one frame.

**And the answer is the frame callback, the buffer release, and the backpressure.** It comes back
when that frame has reached the screen, and it names the buffers the compositor has stopped
reading.

- As a **frame callback** it is the cue to draw the next frame. A client that drew on a timer would
  be drawing frames the screen never shows.
- As a **buffer release** it is what makes reuse safe. A client that drew into a buffer the
  compositor was still reading would tear.
- As **backpressure** it is what stops a client outrunning the display. There is no queue to fill,
  because the client is holding the only permission to draw.

Three round trips collapsed into one. A client with two buffers draws into whichever the last
answer handed back, and that is the whole of double buffering.

**Damage is in buffer pixels and never in logical units.** A rectangle in logical units has to be
rounded outward by whoever receives it, and a rounded rectangle is either a copy of pixels nobody
changed or -- if anyone ever rounds it the other way -- a pixel left stale. The client knows which
pixels it wrote. It says so.

## What to be, and when that changes

```capnp
configure @0 (since :UInt32) -> (configuration :Configuration);
```

Answered at once when `since` is not the generation the window is on now, and left pending until it
is. This is the shape `Display.watch` already has and it is here for the same reason: one
compositor serves every client through one channel each, so there is nowhere to keep "what this
client has seen" that is not the client itself. A client passes back what it last drew for and
cannot miss a change that happened while it was drawing.

A window changes size because the screen did, or because the layout did. Those are the same event
to a client, which is the point: a window that could tell them apart would be a window with an
opinion about the layout.

**A window exists from `createWindow` and is visible from its first commit.** There is no map
message. A window with nothing in it has nothing to show, and a message saying so would be a
message the compositor could act on before there was anything to act on. Closing the channel
destroys the window, which is how every other per-caller object here ends.

## Where a window goes is not the window's business

A client never asks for a position and is never told one. `Layout` decides, out of the set of
windows and the size of the output, and hands each one a rectangle.

That is what makes a tiling shell a change to one class rather than a change to the protocol, and
it is why the policy can start as "one window fills the screen" without that being a shape anything
has to be rescued from later. It is also the honest description of what a tiling system is: the
windows do not negotiate, they are placed.

A window dragged by its caption or pulled by an edge is not an exception to that. What moved is not
the window asking to be somewhere -- it is a person telling the layout where to put it, through the
frame, which is the compositor's. `Layout` still decides; it has simply been told.

## A window is drawn inside a frame, and the frame is not the window's

A window has a border, a caption with its name in it, and three buttons at the right of that
caption. None of it is the client's. The client is configured with the rectangle that is left --
the **content** -- and is never told there is anything around it.

That is forced rather than chosen. A client never asks to be anywhere and is never told where it
is, so a client cannot resize itself by an edge: it does not know where its edges are. Drawing the
frame here also means the protocol says nothing about decorations at all. `Layout` places the whole
window, chrome included, because that is what a person drags; `Frame` insets it; and the client
sees a smaller window and a `configure` it already knew how to answer.

**The frame is in the output's pixels and nothing else.** `pixelsFor(x) + pixelsFor(width)` is not
`pixelsFor(x + width)`, so a frame inset in logical units would be a content rectangle whose edges
missed the border drawn around it. The rectangle is converted once and every inset is subtracted in
pixel space; what goes back to the client is `logicalFor` of that, which rounds down, so a window is
never told it is larger than the memory it will be given.

**A window whose frame is its content has no chrome.** That is what an undecorated window is, and it
is what every case in `scene_test.cpp` places -- which is what keeps those tests about compositing
rather than about decoration.

The metrics are Windows 2000's own numbers rather than numbers that look about right, in logical
units at 1.0: a four-ring border -- a raised outer edge, a raised inner one, and two rings of face
to take hold of -- an eighteen-unit caption, an icon of sixteen at its left, and buttons sixteen
across by fourteen down at its right, inset two, with no gap between minimize and maximize and two
before close. They scale like a glyph does, because a border is a physical size.

Two things in that are decisions rather than measurements. **The gap is before close alone**, which
is what makes the one button with consequences the one hardest to press by accident. And **minimize
is drawn like the other two** although it does nothing -- there is no taskbar for a window to become
an entry in -- because a caption with one button missing, or with one drawn differently from its
neighbours, reads as broken rather than as honest.

The caption itself is a horizontal gradient, dark at the left and light at the right, and the
inactive one is the same shape in grey: two states of one object rather than two colours.

**The icon is the same picture for every window**, the way there is one arrow for every pointer.
Which program a window belongs to is not something this protocol carries, and an icon that stood
for a particular one would be a promise nothing here can keep. What it is for is the left margin:
a caption whose text begins hard against the frame has nothing holding it there.

## A press on the frame is a grab

A held button locks the pointer to the window it went down in and to the part of it that was under
it, until the button comes up. Most of an edge resize happens with the pointer outside the window,
so without this there is nothing to resize with; and it settles the other half of the same question,
which is that a drag begun inside a window stays that window's after it leaves.

What a drag means is `Seat`'s to work out and `Layout`'s to allow. The seat answers where the frame
should be now, in the output's pixels; the layout takes it in logical units and decides whether a
window may be there -- at least the minimum, no larger than the screen, and far enough inside it
that the caption is still somewhere a pointer can reach. A window that has been dragged keeps what
it was given; one that has not follows the screen.

**A caption button fires on the release, and only over the button the press went down on.** That is
what a Windows 2000 button does, and it is what lets a press be taken back. Nothing is drawn for a
hover: a classic caption button has no such state, so a frame that carried it would be redrawn every
time the pointer crossed it for a picture nobody could tell apart.

## Close asks, and the client's going is the answer

Pressing close asks the window to go, on the queue that already carries what has happened to it.
Nothing here forces a client that does not answer: the window is the client's until its channel
closes, and what closing means -- saving, asking somebody, refusing -- is the client's too. What
takes the window down is that channel going, which is how every other per-caller object here ends.

That works because a channel really does close when a client lets go of it, and it did not before
this. A binding made through a handle held the object it watched until its **last packet was read**,
and a program that closes a handle and stops running its loop never reads one -- so the endpoint
outlived the handle and the compositor was never told. Giving the binding up now lets go of what it
watched, which is what `kernel/include/kernel/observer.h` always claimed it did. A client that exits
without closing anything works for the same reason: tearing a process down clears its handles.

An `rpc::Server` says when its loop has ended, because otherwise nothing would look. A compositor
repaints when a window commits a frame or the pointer moves, and a client that has gone does
neither.

## One pointer, one keyboard, two focuses

A driver reports what its device reported and nothing more. Where that puts the pointer on this
screen is the compositor's arithmetic, because turning a position in a tablet's own units -- or a
mouse's bare "it moved" -- into a place on a screen needs to know how large the screen is, and a
driver has no business knowing that. So the cursor lives in the `Seat`, and `drivers/pointer.capnp`
carries both kinds of motion without deciding anything.

**Two focuses, not one.** The keyboard's follows the layout; the pointer's follows the pointer. They
are the same window whenever one window covers the screen, which is every arrangement there is
today. They are still different questions, and a system with only one of them would have to grow the
other rather than rename it.

What a window is told arrives on `Window.input`, which is pending while nothing has happened -- the
shape `Keyboard.read` and `Stream.read` already have. A window that stops reading loses its oldest
events rather than stopping the pointer for everyone: input is like a log line in that respect and
unlike a frame.

**Coordinates are in the window's own logical units.** A client lays itself out in the units
`configure` gave it, so that is what it hit-tests against. Damage is the other way round for the
opposite reason -- it describes memory. Nothing below a logical unit is carried, so at a scale of
2.0 two neighbouring pixels are one position; a fixed-point coordinate is what would fix that.

**The cursor is drawn by the compositor, last and over everything.** Nothing is saved underneath it,
because a composite is a redraw out of the window buffers rather than an edit of the screen -- the
same property that makes uncovering a window free. It is a picture rather than a plane: virtio-gpu's
cursor queue stays unused. And it is scaled like a glyph is, because a cursor is a physical size.

## What is not here

Named so that their absence is a decision rather than an oversight.

**Choosing which window is typed at.** The keyboard follows the top of the layout, and nothing can
be clicked to change that -- not even the caption, which moves a window without raising it. It is
the honest rule while there is one window; a layout with two of them side by side is what makes it a
decision.

**Anything to do about a client that ignores close.** It keeps its window. Doing more needs a way
to know that a client has stopped answering rather than merely being slow, and nothing needs that
yet -- a window nobody can close is a program somebody can still end.

**Anything else on a frame.** No system menu behind the icon, no double click to maximize -- the
seat has no clock in it -- and no cursor that changes over an edge, there being one arrow. No
snapping, and no minimize, there being nowhere to minimize to.

**Relative pointers.** `drivers/pointer.capnp` carries relative motion and `Seat` moves the cursor
by it, but nothing produces it: both machines are given a tablet. A mouse is a driver that fills in
the other half of the schema, and an acceleration curve nobody has had to choose yet.

**Touch.** There is no touch device class. A button held down does lock the pointer to what it went
down on, which is what an edge resize needs, but nothing here is a gesture.

**Key repeat as a policy.** `KeyAction` carries `repeat` and it reaches the window, which is what a
line editor needs. How fast a held key repeats is the device's decision here and not the
compositor's.

**A cursor a client can choose.** One arrow, drawn by the compositor. A window saying what the
pointer should look like over it is a message this protocol does not have.

**Direct scanout.** A window that covers the whole output at the output's own scale is still
copied, once, into the framebuffer. Removing that copy means `Display` accepting a pageset instead
of handing one out, which is a change to the driver interface rather than to this one, and it is
worth making when there is something whose frame rate it decides.

**Blending, subsurfaces and popups.** One opaque format -- the display's -- and one role. A menu
that overhangs its window is a second role and a second set of placement rules; translucency is a
per-pixel alpha the scanout format does not carry.

That is about a *window* being see-through, and it is not what a glyph does. Antialiased text is a
coverage read out of the rasterizer and mixed into an opaque destination one pixel at a time; the
buffer stays opaque and the format never grows a channel. `library/font`'s `mix` is that arithmetic
and is the only place in the tree that reads a pixel before writing it.

**A hardware cursor.** virtio-gpu's cursor queue is queue one and is unused. It needs a cursor to
put on it, and there is no pointer yet.

**vblank.** The device exposes no frame boundary, so there is nothing to synchronise to. A commit
is paced by the flush that carries it, which is honest: the screen has shown the frame when the
device says it has.

**GPU rendering.** No VIRGL is negotiated and no 3D context exists. Clients draw with the
processor, into memory, which is what makes a compositor affordable as a program.

**More than one output.** One scanout, one `Layout`, one screen. A second is a second of each and
a question about which windows belong to which, and nothing needs it.

**A second terminal.** Two windows running two shells needs a pty or a second `Input`, which
`services/terminal.md` already names under its own "What is not here". Windows are the half of that
question this document answers.

**Remoting, and X11.** Neither is wanted. A window here is memory two processes share on one
machine, and that assumption is load-bearing in `acquire`.

## Phases

| | | |
|---|---|---|
| 0 | This document | done |
| 1 | The protocol, the Compositor, `Scene` and `Layout` with their tests, the client library | done |
| 2 | The Console draws into a window, and the font follows the scale | done |
| 3 | A pointer driver, and a `Seat` that routes both devices to the focused window | done |
| 4 | A frame: a caption with buttons, a grab, and a window that can be moved, resized and closed | done |
| 5 | Tiling: more than one window, and a way to put a program in one | |

Phase 1 has a client already -- the test suite, which opens a window and paints into it -- so it is
checkable before anything real depends on it. Phase 2 is the phase whose output is identical to its
input: the same shell, the same glyphs, the same screen, reached a different way. That is what makes
it exactly checkable, and it is why the console moves before anything else does.

Phases 3 and 4 lean on each other the way phases 3 and 4 of `services/terminal.md` did: a pointer
with one window has little to point at, and a window nobody can take hold of has little use for a
pointer. They are still separate, because a cursor moving over one window is a thing that can be
seen to work -- and because the routing underneath it is a rule, which means it is a test rather
than something only a person at a screen can check.

Phase 4 is what phase 5 is built out of. Tiling decides where windows go; a frame is what says which
one you are looking at and gives you something to take hold of, and both of those are wanted whether
the layout tiles or not.
