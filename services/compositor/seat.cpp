/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where the pointer is and who is being typed at
 *   Desktop Core Program
 **********************************************************/
#include "seat.h"

namespace desktop::compositor {
namespace {

// The order drivers/pointer.capnp declares them in.
constexpr uint8_t kMotionNone = 0;
constexpr uint8_t kMotionAbsolute = 1;
constexpr uint8_t kMotionRelative = 2;

// And drivers/pointer.capnp's ButtonAction, in the order it declares them.
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;

// The one button a frame answers to. A window is moved and resized with the left button and with
// nothing else; what the others do over chrome is a menu, and there is no menu.
constexpr uint16_t kLeftButton = 1;

bool movesLeftEdge(Part part) {
  return part == Part::kLeft || part == Part::kTopLeft || part == Part::kBottomLeft;
}

bool movesRightEdge(Part part) {
  return part == Part::kRight || part == Part::kTopRight || part == Part::kBottomRight;
}

bool movesTopEdge(Part part) {
  return part == Part::kTop || part == Part::kTopLeft || part == Part::kTopRight;
}

bool movesBottomEdge(Part part) {
  return part == Part::kBottom || part == Part::kBottomLeft || part == Part::kBottomRight;
}

bool isButton(Part part) {
  return part == Part::kMinimize || part == Part::kMaximize || part == Part::kClose;
}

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

  // The keyboard follows the top of the layout. Nothing has to be clicked on, because nothing here
  // yet has two windows a person could choose between; what makes this the rule rather than an
  // accident is that the layout decides, and tiling is where the layout learns to be told.
  refocus(windows_.empty() ? 0 : windows_.back().window, into);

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
    under_ = windowAt(x_, y_);
    enter(insideOf(x_, y_), into);
  }
}

Rectangle Seat::dragged(int32_t x, int32_t y) const {
  auto dx = static_cast<int64_t>(x) - grabX_;
  auto dy = static_cast<int64_t>(y) - grabY_;

  auto left = static_cast<int64_t>(grabFrame_.x);
  auto top = static_cast<int64_t>(grabFrame_.y);
  auto right = static_cast<int64_t>(grabFrame_.right());
  auto bottom = static_cast<int64_t>(grabFrame_.bottom());

  auto moving = grab_ == Part::kCaption;

  if (moving) {
    left += dx;
    right += dx;
    top += dy;
    bottom += dy;
  } else {
    left += movesLeftEdge(grab_) ? dx : 0;
    right += movesRightEdge(grab_) ? dx : 0;
    top += movesTopEdge(grab_) ? dy : 0;
    bottom += movesBottomEdge(grab_) ? dy : 0;
  }

  // An edge pushed past the one opposite stops at the minimum rather than turning the window inside
  // out. The edge that moves is the one that gives, because the other one is not being dragged.
  auto minimumWidth = static_cast<int64_t>(chrome_.minimumWidth());
  auto minimumHeight = static_cast<int64_t>(chrome_.minimumHeight());

  if (right - left < minimumWidth) {
    if (movesLeftEdge(grab_)) {
      left = right - minimumWidth;
    } else {
      right = left + minimumWidth;
    }
  }

  if (bottom - top < minimumHeight) {
    if (movesTopEdge(grab_)) {
      top = bottom - minimumHeight;
    } else {
      bottom = top + minimumHeight;
    }
  }

  // A rectangle is unsigned, so a window dragged off the top left is held at it. A move keeps its
  // size and a resize gives up the pixels it cannot have.
  if (left < 0) {
    right = moving ? right - left : right;
    left = 0;
  }

  if (top < 0) {
    bottom = moving ? bottom - top : bottom;
    top = 0;
  }

  return {static_cast<uint32_t>(left), static_cast<uint32_t>(top),
          static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)};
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
  // wherever it has got to, because most of an edge resize happens outside the window.
  if (grabbed_ && grab_ != Part::kContent) {
    gesture.window = grabbed_;
    gesture.pressed = isButton(grab_) ? grab_ : Part::kNone;

    if (resizes(grab_) || grab_ == Part::kCaption) {
      gesture.moved = true;
      gesture.frame = dragged(x_, y_);
    }

    if (button == kLeftButton && action == kRelease) {
      // A button fires only when the release is over the one the press went down on, which is what
      // a Windows 2000 button does and what lets a press be taken back.
      if (isButton(grab_) && chrome_.hit(grabFrame_, x_, y_) == grab_) {
        gesture.closed = grab_ == Part::kClose;
        gesture.maximized = grab_ == Part::kMaximize;
      }

      gesture.pressed = Part::kNone;
      grabbed_ = 0;
      grab_ = Part::kNone;
    }

    return gesture;
  }

  if (!grabbed_) {
    under_ = windowAt(x_, y_);
    enter(insideOf(x_, y_), into);

    // A press on anything but the content is the frame's. It takes the pointer and nothing of it
    // reaches the client, which is the whole of what makes the chrome the compositor's.
    if (button == kLeftButton && action == kPress && under_) {
      const auto *frame = placementOf(under_);
      auto part = frame ? chrome_.hit(frame->frame, x_, y_) : Part::kNone;

      if (part != Part::kContent && part != Part::kNone) {
        grabbed_ = under_;
        grab_ = part;
        grabX_ = x_;
        grabY_ = y_;
        grabFrame_ = frame->frame;

        gesture.window = grabbed_;
        gesture.pressed = isButton(part) ? part : Part::kNone;
        return gesture;
      }

      if (part == Part::kContent) {
        grabbed_ = under_;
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
