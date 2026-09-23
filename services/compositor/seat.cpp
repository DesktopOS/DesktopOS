/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where the pointer is and who is being typed at
 *   Desktop Core Program
 **********************************************************/
#include "seat.h"

#include <icons/cursors.h>

namespace desktop::compositor {
namespace {

// The order drivers/pointer.capnp declares them in.
constexpr uint8_t kMotionNone = 0;
constexpr uint8_t kMotionAbsolute = 1;
constexpr uint8_t kMotionRelative = 2;

// And drivers/pointer.capnp's ButtonAction, in the order it declares them.
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;

// The one button a frame answers to. A divider is dragged and a caption button pressed with the
// left button and with nothing else; what the others do over chrome is a menu, and there is no
// menu.
constexpr uint16_t kLeftButton = 1;

bool isButton(Part part) { return part == Part::kMinimize || part == Part::kClose; }

int32_t clamp(int32_t value, int32_t limit) {
  if (value < 0) {
    return 0;
  }

  return (limit > 0 && value >= limit) ? limit - 1 : value;
}
} // namespace

void Seat::attach(uint32_t width, uint32_t height, uint32_t scale) {
  width_ = width;
  height_ = height;
  chrome_ = Frame(scale);
  x_ = clamp(x_, static_cast<int32_t>(width_));
  y_ = clamp(y_, static_cast<int32_t>(height_));
}

void Seat::axes(bool absolute, uint32_t width, uint32_t height) {
  absolute_ = absolute;
  axisWidth_ = width;
  axisHeight_ = height;
}

const Placement *Seat::placementOf(uint32_t window) const {
  for (const auto &placement : windows_) {
    if (placement.window == window) {
      return &placement;
    }
  }

  return nullptr;
}

uint32_t Seat::windowAt(int32_t x, int32_t y) const {
  if (x < 0 || y < 0) {
    return 0;
  }

  auto point = Rectangle{static_cast<uint32_t>(x), static_cast<uint32_t>(y), 1, 1};
  for (auto index = windows_.size(); index > 0; --index) {
    const auto &placement = windows_[index - 1];
    if (!placement.frame.meet(point).empty()) {
      return placement.window;
    }
  }

  return 0;
}

Part Seat::partAt(uint32_t window, int32_t x, int32_t y) const {
  const auto *placement = placementOf(window);
  if (placement == nullptr) {
    return Part::kNone;
  }

  return placement->frame == placement->content ? Part::kContent
                                                : chrome_.hit(placement->frame, x, y);
}

std::string_view cursorFor(Part part) {
  switch (part) {
  case Part::kLeft:
  case Part::kRight:
    return icons::cursors::kResizeEw;
  case Part::kTop:
  case Part::kBottom:
    return icons::cursors::kResizeNs;
  case Part::kTopLeft:
  case Part::kBottomRight:
    return icons::cursors::kResizeNwse;
  case Part::kTopRight:
  case Part::kBottomLeft:
    return icons::cursors::kResizeNesw;
  case Part::kContent:
    return {};
  case Part::kNone:
  case Part::kCaption:
  case Part::kMinimize:
  case Part::kClose:
    break;
  }
  return icons::cursors::kArrow;
}

Part Seat::part() const { return grabbed_ ? grab_ : partAt(pointing_.window, x_, y_); }

void Seat::repoint() {
  pointing_.window = windowAt(x_, y_);

  // Only buttons. Pointing at a border or at a caption changes no picture, so there is nothing for
  // a frame to be told about one.
  auto part = partAt(pointing_.window, x_, y_);
  pointing_.hovered = isButton(part) ? part : Part::kNone;
}

uint32_t Seat::insideOf(int32_t x, int32_t y) const {
  auto window = windowAt(x, y);
  const auto *placement = placementOf(window);
  if (placement == nullptr) {
    return 0;
  }

  auto point = Rectangle{static_cast<uint32_t>(x), static_cast<uint32_t>(y), 1, 1};
  return placement->content.meet(point).empty() ? 0 : window;
}

void Seat::localTo(const Placement &placement, int32_t &x, int32_t &y) const {
  auto scale = placement.scale ? placement.scale : kUnitScale;
  x = static_cast<int32_t>(
      (static_cast<int64_t>(x - static_cast<int32_t>(placement.content.x)) * kUnitScale) / scale);
  y = static_cast<int32_t>(
      (static_cast<int64_t>(y - static_cast<int32_t>(placement.content.y)) * kUnitScale) / scale);
}

void Seat::leave(std::vector<Delivery> &into) {
  if (!over_) {
    return;
  }

  Event event;
  event.kind = Input::kLeave;
  into.push_back({over_, event});
  over_ = 0;
}

void Seat::enter(uint32_t window, std::vector<Delivery> &into) {
  if (over_ == window) {
    return;
  }

  leave(into);
  if (!window) {
    return;
  }

  over_ = window;

  Event event;
  event.kind = Input::kEnter;
  event.x = x_;
  event.y = y_;
  if (const auto *placement = placementOf(window)) {
    localTo(*placement, event.x, event.y);
  }

  into.push_back({window, event});
}

void Seat::refocus(uint32_t window, std::vector<Delivery> &into) {
  if (focus_ == window) {
    return;
  }

  if (focus_) {
    Event event;
    event.kind = Input::kUnfocused;
    into.push_back({focus_, event});
  }

  focus_ = window;

  if (focus_) {
    Event event;
    event.kind = Input::kFocused;
    into.push_back({focus_, event});
  }
}

void Seat::place(std::vector<Placement> windows, std::vector<Delivery> &into) {
  windows_ = std::move(windows);

  // The keyboard stays where it was put. Laying the windows out again is not somebody choosing a
  // different one, so a rearrangement -- a window arriving, one leaving, a divider moving -- leaves
  // the focus alone unless the window holding it has gone. Then it falls to the newest of what is
  // left, because a screen with windows on it and nothing being typed at swallows every key.
  if (focus_ == 0 || placementOf(focus_) == nullptr) {
    refocus(windows_.empty() ? 0 : windows_.back().window, into);
  }

  // A grab on a window that has gone is not a grab. The drag it was part of ends where the window
  // did, which is what stops a release afterwards being a click on nothing.
  if (grabbed_ && placementOf(grabbed_) == nullptr) {
    grabbed_ = 0;
    grab_ = Part::kNone;
  }

  // And the pointer follows the pointer. A window that moved out from under it is a leave even
  // though nothing moved. A grab holds it where it is: a window being dragged is being dragged out
  // from under the pointer every frame, and leaving it each time is not what happened.
  if (placed_ && !grabbed_) {
    repoint();
    enter(insideOf(x_, y_), into);
  }
}

Gesture Seat::pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
                      int32_t scrollVertical, int32_t scrollHorizontal,
                      std::vector<Delivery> &into) {
  Gesture gesture;
  auto was = x_;
  auto wasY = y_;

  if (motion == kMotionAbsolute && axisWidth_ && axisHeight_) {
    x_ = clamp(static_cast<int32_t>((static_cast<int64_t>(x) * width_) / axisWidth_),
               static_cast<int32_t>(width_));
    y_ = clamp(static_cast<int32_t>((static_cast<int64_t>(y) * height_) / axisHeight_),
               static_cast<int32_t>(height_));
    placed_ = true;
  } else if (motion == kMotionRelative) {
    x_ = clamp(x_ + x, static_cast<int32_t>(width_));
    y_ = clamp(y_ + y, static_cast<int32_t>(height_));
    placed_ = true;
  } else if (motion != kMotionNone) {
    return gesture;
  }

  if (!placed_) {
    // A button or a wheel before the pointer has ever said where it is. There is nowhere to send
    // it: which window it belongs to is the question the position answers.
    return gesture;
  }

  // A held button on a frame is a drag, and the pointer belongs to that frame until it comes up --
  // wherever it has got to, because most of an edge drag happens outside the window.
  //
  // A drag on the caption reports nothing. There is nowhere for a tiled window to be moved to, and
  // the grab is kept only so that the drag does not leak into the client underneath.
  if (grabbed_ && grab_ != Part::kContent) {
    gesture.window = grabbed_;

    // A held caption button follows the pointer: it comes back up when the pointer is dragged off
    // it and goes down again when the pointer returns, so that a press can be seen to be taken
    // back before the release that would have fired it.
    pointing_.pressed =
        isButton(grab_) && chrome_.hit(grabFrame_, x_, y_) == grab_ ? grab_ : Part::kNone;

    if (resizes(grab_)) {
      // Where the edges this grip moves have reached, carrying the offset the pointer took hold of
      // them at so that an edge does not jump to the pointer on the first report of a drag.
      gesture.dragged = true;
      gesture.grip = grab_;
      gesture.x = static_cast<int32_t>(movesLeftEdge(grab_) ? grabFrame_.x : grabFrame_.right()) +
                  (x_ - grabX_);
      gesture.y = static_cast<int32_t>(movesTopEdge(grab_) ? grabFrame_.y : grabFrame_.bottom()) +
                  (y_ - grabY_);
    }

    if (button == kLeftButton && action == kRelease) {
      // A button fires only when the release is over the one the press went down on, which is what
      // a Windows 2000 button does and what lets a press be taken back.
      gesture.closed = grab_ == Part::kClose && chrome_.hit(grabFrame_, x_, y_) == grab_;
      pointing_.pressed = Part::kNone;
      grabbed_ = 0;
      grab_ = Part::kNone;

      // The drag is over, so the pointer is merely over whatever it is over again -- which is the
      // button it was just released on, if it was released on one.
      repoint();
    }

    return gesture;
  }

  if (!grabbed_) {
    repoint();
    enter(insideOf(x_, y_), into);

    // A press on anything but the content is the frame's. It takes the pointer and nothing of it
    // reaches the client, which is the whole of what makes the chrome the compositor's.
    if (button == kLeftButton && action == kPress && pointing_.window) {
      // Wherever on the window it landed, and before anything else it does. Pressing a window is
      // how one is chosen, and that holds for its border and its caption as much as its content.
      refocus(pointing_.window, into);

      auto part = partAt(pointing_.window, x_, y_);

      if (part != Part::kContent && part != Part::kNone) {
        grabbed_ = pointing_.window;
        grab_ = part;
        grabX_ = x_;
        grabY_ = y_;
        grabFrame_ = placementOf(pointing_.window)->frame;

        gesture.window = grabbed_;

        // Held down rather than merely pointed at, which is a different picture.
        pointing_.hovered = Part::kNone;
        pointing_.pressed = isButton(part) ? part : Part::kNone;
        return gesture;
      }

      if (part == Part::kContent) {
        grabbed_ = pointing_.window;
        grab_ = Part::kContent;
      }
    }
  }

  // From here it is the client's. A grab on the content keeps it there even once the pointer has
  // left, so a drag that began inside a window is that window's drag until the button comes up.
  if (grabbed_ && grab_ == Part::kContent && button == kLeftButton && action == kRelease) {
    grabbed_ = 0;
    grab_ = Part::kNone;
  }

  const auto *placement = over_ ? placementOf(over_) : nullptr;
  if (placement == nullptr) {
    return gesture;
  }

  auto localX = x_;
  auto localY = y_;
  localTo(*placement, localX, localY);

  // Motion first, so that a button arrives at a window that has already been told where the
  // pointer is. A press and the place it happened are the same event to whoever receives them.
  if (motion != kMotionNone && (x_ != was || y_ != wasY)) {
    Event event;
    event.kind = Input::kMotion;
    event.x = localX;
    event.y = localY;
    into.push_back({over_, event});
  }

  if (button) {
    Event event;
    event.kind = Input::kButton;
    event.x = localX;
    event.y = localY;
    event.code = button;
    event.action = action;
    into.push_back({over_, event});
  }

  if (scrollVertical || scrollHorizontal) {
    Event event;
    event.kind = Input::kScroll;
    event.x = localX;
    event.y = localY;
    event.scrollVertical = scrollVertical;
    event.scrollHorizontal = scrollHorizontal;
    into.push_back({over_, event});
  }

  return gesture;
}

void Seat::focusOn(uint32_t window, std::vector<Delivery> &into) {
  if (window != 0 && placementOf(window) == nullptr) {
    return;
  }

  refocus(window, into);
}

void Seat::key(uint16_t code, uint8_t action, std::vector<Delivery> &into) {
  if (!focus_) {
    return;
  }

  Event event;
  event.kind = Input::kKey;
  event.code = code;
  event.action = action;
  into.push_back({focus_, event});
}
} // namespace desktop::compositor
