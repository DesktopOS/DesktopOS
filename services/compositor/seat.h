/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where the pointer is and who is being typed at
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "scene.h"
#include <cstdint>
#include <string_view>
#include <vector>

namespace desktop::compositor {

// What a window is told. The same set services/compositor/window.capnp carries, named again here
// because this class has no schema in it -- which is what lets every routing rule below be a test
// on the build machine, the way Input and Escape are testable without a screen.
enum class Input {
  kKey,
  kMotion,
  kButton,
  kScroll,
  kEnter,
  kLeave,
  kFocused,
  kUnfocused,

  // And the one thing on this queue that is neither the keyboard nor the pointer: a request that
  // the window go away, which is what pressing close on its frame amounts to. It arrives here
  // rather than on a call of its own because the queue is already what has happened to a window,
  // and a close that overtook the keys before it would be a close out of order.
  kClose,

  // Queued input was lost; clear held keys, buttons and transient interaction.
  kReset,
};

// One thing that happened, in the coordinates of whichever window it is going to.
//
// `code` is the ordinal of the Key or the Button the device class named, carried as a number so
// that this file needs neither enum. The compositor casts it back on the way to the wire, which is
// the one place the two spellings meet.
struct Event {
  Input kind = Input::kMotion;
  int32_t x = 0;
  int32_t y = 0;
  uint16_t code = 0;

  // The ordinal of the KeyAction or the ButtonAction, carried rather than collapsed to a flag: a
  // key has three of them and autorepeat is one, which a line editor tells apart from a press.
  uint8_t action = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;
};

struct Delivery {
  uint32_t window = 0;
  Event event;
};

// What one pointer report asked a window's frame for.
//
// A frame is the compositor's, so a press on one is not something any client hears about. It comes
// back here instead, as the two things a caller can act on: an edge that has been pulled somewhere,
// and a completed click on a caption button. What the frame should look like is not here; that
// outlives any one report, and is Pointing below.
struct Gesture {
  uint32_t window = 0;

  // A drag on an edge or a corner of the frame. `grip` says which edges are being pulled and so
  // which of `x` and `y` means anything; both are in the output's pixels, and each is where that
  // edge has reached -- the pointer less the offset it took hold of the edge at, so the edge stays
  // under the finger.
  //
  // Where the window ends up is not decided here. Windows are tiled, so an edge is either a divider
  // between two of them or the screen's own, and only the Layout knows which.
  bool dragged = false;
  Part grip = Part::kNone;
  int32_t x = 0;
  int32_t y = 0;

  // A press and a release on the same caption button, which is what a click on one is.
  bool closed = false;
};

// What the pointer is doing to a frame, which is what a frame has to be drawn as.
//
// Standing state rather than one report's answer, which is why it is not in the Gesture: a button
// stays raised for as long as the pointer is on it, and the report that moved the pointer there is
// long over. `window` is whose frame the pointer is in, `hovered` the caption button under it and
// `pressed` the one being held down. Never both at once: a button being pressed is not also merely
// pointed at. `pressed` holds only while the pointer is over that same button, so dragging off a
// held button lets it back up and coming back presses it again.
struct Pointing {
  uint32_t window = 0;
  Part hovered = Part::kNone;
  Part pressed = Part::kNone;

  bool operator==(const Pointing &) const = default;
};

// The cursor a part of a frame shows, by its name in the Cursors set: a resize arrow along the
// edges a drag on that part moves, and the arrow on the caption and its buttons. Empty for
// kContent, whose cursor is its client's. A caller asks the Layout which edges really move first --
// an edge of the screen is not a divider, and a resize arrow on one would be a promise nothing
// keeps.
std::string_view cursorFor(Part part);

// A window and where it is, in the output's pixels, with the scale it was given.
//
// Two rectangles, because a window is two things to a pointer. `frame` is the whole of it, chrome
// included, and is what decides which window is under the pointer -- the caption is part of the
// window even though nothing of the client is there. `content` is what a client's coordinates are
// measured against, and it is the only part of a window an event ever reaches it from.
struct Placement {
  uint32_t window = 0;
  Rectangle frame;
  Rectangle content;
  uint32_t scale = kUnitScale;
};

// One pointer, one keyboard, one focus.
//
// There is one of each device and one screen, so there is one of these -- the same arrangement the
// console's Input has, for the same reason. What it owns is the cursor: a driver reports what its
// device reported and nothing more, because turning motion into a position needs to know how large
// the screen is and only this knows that.
//
// Two focuses, not one. The keyboard's is clicked on and the pointer's follows the pointer: a press
// anywhere on a window makes it the one being typed at, and it stays that until another one is
// pressed or it goes away. They are different questions -- a pointer crossing a window is not
// somebody choosing it -- and a system with only one of them would have to grow the other.
class Seat {
public:
  // The screen, in the output's pixels, and how dense it is. The cursor is kept inside it; the
  // scale is what says how wide a border is to aim at.
  void attach(uint32_t width, uint32_t height, uint32_t scale);

  // What the pointer device counts in. An absolute device's range is scaled onto the screen; a
  // relative one moves the cursor by what it reports and has no range to give.
  void axes(bool absolute, uint32_t width, uint32_t height);
  bool absolute() const { return absolute_; }

  // The windows, bottom to top. Called after every layout, and it is what can change which window
  // is being typed at or pointed at -- so it answers deliveries like everything else here.
  void place(std::vector<Placement> windows, std::vector<Delivery> &into);

  // One pointer report, as drivers/pointer.capnp describes it. `motion` is none, absolute or
  // relative in that order, matching the wire enum.
  //
  // The answer is what the report meant to a frame, and `into` is what it meant to a client. A
  // report is one or the other and never both: the chrome around a window is not the window.
  Gesture pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
                  int32_t scrollVertical, int32_t scrollHorizontal, std::vector<Delivery> &into);

  // One key, which goes to whichever window is being typed at and nowhere when that is nobody.
  void key(uint16_t code, uint8_t action, std::vector<Delivery> &into);

  // Says who is being typed at, which is what a window arriving asks for. A press does the same
  // thing without being asked; this is for the windows nobody has clicked on yet.
  void focusOn(uint32_t window, std::vector<Delivery> &into);

  // Where the cursor is, in the output's pixels.
  int32_t x() const { return x_; }
  int32_t y() const { return y_; }

  // Whether the pointer has ever said where it is. Nothing draws a cursor before it has: a pointer
  // that has not moved is a pointer whose position would be a guess.
  bool placed() const { return placed_; }

  // Who is being typed at, and whose content is being pointed at. Zero is nobody.
  uint32_t focus() const { return focus_; }
  uint32_t over() const { return over_; }

  // And whose frame is, which is the other question: the caption of a window is that window even
  // though nothing of the client is there.
  uint32_t under() const { return pointing_.window; }

  // And what that frame has to look like. A caller redraws when this changes and not on every
  // report, which is what keeps a pointer crossing a caption from repainting it.
  const Pointing &pointing() const { return pointing_; }

  // The part of under()'s frame the pointer is on, which is what decides the cursor. While a button
  // is held it is the part the press took hold of, wherever the pointer has gone since: an edge
  // being dragged keeps its resize arrow, and a drag that began in content keeps its client's.
  Part part() const;

private:
  // The window whose frame a point is in, or zero. Topmost first, because that is what is seen.
  uint32_t windowAt(int32_t x, int32_t y) const;

  // And the one whose content it is in, which is the only window an event ever reaches a client
  // from. A point on a caption is over a window and inside nothing.
  uint32_t insideOf(int32_t x, int32_t y) const;

  const Placement *placementOf(uint32_t window) const;

  // The part of a window's frame a point is in. An undecorated window is all content: there is no
  // chrome on it to be in.
  Part partAt(uint32_t window, int32_t x, int32_t y) const;

  // Where the pointer is on the chrome now. Not called while a button is held: a grab holds both
  // the window and the hover where they were, because a drag belongs to what it started on.
  void repoint();

  // The point, in a window's own logical units. A window is measured in those, so what it is
  // pointed at is in those too -- damage is in pixels because it describes memory, and this
  // describes a place in a picture.
  void localTo(const Placement &placement, int32_t &x, int32_t &y) const;

  void enter(uint32_t window, std::vector<Delivery> &into);
  void leave(std::vector<Delivery> &into);
  void refocus(uint32_t window, std::vector<Delivery> &into);

  uint32_t width_ = 0;
  uint32_t height_ = 0;

  bool absolute_ = false;
  uint32_t axisWidth_ = 0;
  uint32_t axisHeight_ = 0;

  int32_t x_ = 0;
  int32_t y_ = 0;
  bool placed_ = false;

  std::vector<Placement> windows_;
  uint32_t focus_ = 0;
  uint32_t over_ = 0;
  Pointing pointing_;

  // How wide a border is and where the buttons are, which follows the output's scale.
  Frame chrome_{kUnitScale};

  // A held button locks the pointer to the window it went down in and to the part of it that was
  // under it. That is what makes a drag that leaves a window still that window's drag -- and it is
  // the whole of what an edge resize needs, because the pointer is outside the window for most of
  // one.
  uint32_t grabbed_ = 0;
  Part grab_ = Part::kNone;
  int32_t grabX_ = 0;
  int32_t grabY_ = 0;
  Rectangle grabFrame_;
};
} // namespace desktop::compositor
