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

int32_t clamp(int32_t value, int32_t limit) {
  if (value < 0) {
    return 0;
  }

  return (limit > 0 && value >= limit) ? limit - 1 : value;
}
} // namespace

void Seat::attach(uint32_t width, uint32_t height) {
  width_ = width;
  height_ = height;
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
  // accident is that the layout decides, and phase 4 is where the layout learns to be told.
  refocus(windows_.empty() ? 0 : windows_.back().window, into);

  // And the pointer follows the pointer. A window that moved out from under it is a leave even
  // though nothing moved.
  if (placed_) {
    enter(windowAt(x_, y_), into);
  }
}

void Seat::pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
                   int32_t scrollVertical, int32_t scrollHorizontal, std::vector<Delivery> &into) {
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
    return;
  }

  if (!placed_) {
    // A button or a wheel before the pointer has ever said where it is. There is nowhere to send
    // it: which window it belongs to is the question the position answers.
    return;
  }

  enter(windowAt(x_, y_), into);

  const auto *placement = over_ ? placementOf(over_) : nullptr;
  if (placement == nullptr) {
    return;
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
