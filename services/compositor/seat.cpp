/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where the pointer is and who is being typed at
 *   Desktop Core Program
 **********************************************************/
#include "seat.h"

#include <algorithm>
#include <cstdint>
#include <icons/cursors.h>
#include <utility>
#include <window/drag.h>

namespace desktop::compositor {
namespace {

// In drivers/pointer.capnp's declaration order.
constexpr uint8_t kMotionNone = 0;
constexpr uint8_t kMotionAbsolute = 1;
constexpr uint8_t kMotionRelative = 2;

// drivers/pointer.capnp's ButtonAction, in declaration order.
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;

// drivers/keyboard.capnp's KeyAction for a key let go of.
constexpr uint8_t kKeyRelease = 0;

// The only button frames respond to. Dividers are dragged and caption buttons pressed with the left
// button; other buttons over chrome would open a menu, and there is none.
constexpr uint16_t kLeftButton = 1;

bool isButton(Part part) {
  return part == Part::kClose || part == Part::kFullScreen || part == Part::kFloat;
}

// How many tabs a placement's caption has.
uint32_t tabsOf(const Placement &placement) {
  return placement.tabs.size() > 1 ? static_cast<uint32_t>(placement.tabs.size()) : 1;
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
  threshold_ = pixelsFor(kDragThreshold, scale ? scale : kUnitScale);
  confine(x_, y_, x_, y_);
  confine(cursorX_, cursorY_, cursorX_, cursorY_);
}

void Seat::extend(std::vector<Rectangle> areas) {
  areas_ = std::move(areas);
  confine(x_, y_, x_, y_);
  confine(cursorX_, cursorY_, cursorX_, cursorY_);
}

void Seat::confine(int64_t x, int64_t y, int32_t &intoX, int32_t &intoY) const {
  auto areas = areas_;
  if (areas.empty()) {
    areas.push_back({0, 0, width_, height_});
  }
  auto found = false;
  int64_t best = 0;
  for (const auto &area : areas) {
    if (area.empty()) {
      continue;
    }
    auto nearX = std::clamp<int64_t>(x, area.x, int64_t{area.right()} - 1);
    auto nearY = std::clamp<int64_t>(y, area.y, int64_t{area.bottom()} - 1);
    auto distance = (nearX - x) * (nearX - x) + (nearY - y) * (nearY - y);
    if (!found || (distance < best)) {
      found = true;
      best = distance;
      intoX = static_cast<int32_t>(nearX);
      intoY = static_cast<int32_t>(nearY);
    }
  }
  // Before any screen, the cursor is wherever it was put.
  if (!found) {
    intoX = static_cast<int32_t>(std::clamp<int64_t>(x, INT32_MIN, INT32_MAX));
    intoY = static_cast<int32_t>(std::clamp<int64_t>(y, INT32_MIN, INT32_MAX));
  }
}

bool Seat::move(uint8_t motion, int32_t x, int32_t y, int32_t &atX, int32_t &atY) const {
  if (motion == kMotionAbsolute && axisWidth_ && axisHeight_) {
    auto onto = onto_.empty() ? Rectangle{0, 0, width_, height_} : onto_;
    atX = onto.x + clamp(static_cast<int32_t>((static_cast<int64_t>(x) * onto.width) / axisWidth_),
                         static_cast<int32_t>(onto.width));
    atY =
        onto.y + clamp(static_cast<int32_t>((static_cast<int64_t>(y) * onto.height) / axisHeight_),
                       static_cast<int32_t>(onto.height));
    return true;
  }
  if (motion == kMotionRelative) {
    confine(int64_t{atX} + x, int64_t{atY} + y, atX, atY);
    return true;
  }
  return false;
}

bool Seat::holding() const {
  return std::ranges::any_of(buttons_, [](const Buttons &buttons) { return buttons.held != 0; });
}

void Seat::suppressHeld() {
  for (auto &buttons : buttons_) {
    buttons.suppressed |= buttons.held;
  }
}

void Seat::axes(bool absolute, uint32_t width, uint32_t height, Rectangle onto) {
  absolute_ = absolute;
  axisWidth_ = width;
  axisHeight_ = height;
  onto_ = onto;
}

uint32_t Seat::dragged() const {
  if (!grabbed_ || !dragging_) {
    return 0;
  }
  return grabTab_ < grabWindows_.size() ? grabWindows_[grabTab_] : grabbed_;
}

const Placement *Seat::placementOf(uint32_t window) const {
  for (const auto &placement : windows_) {
    if (placement.window == window) {
      return &placement;
    }
  }

  return nullptr;
}

uint32_t Seat::active() const {
  auto window = lender_ ? lender_ : focus_;
  for (size_t steps = 0; steps < windows_.size(); ++steps) {
    const auto *placement = placementOf(window);
    if (!placement || !placement->popupOwner || !placementOf(placement->popupOwner)) {
      break;
    }
    window = placement->popupOwner;
  }
  return window;
}

bool Seat::ownsPopup(uint32_t owner, uint32_t window) const {
  for (size_t steps = 0; window && steps < windows_.size(); ++steps) {
    const auto *placement = placementOf(window);
    if (!placement || !placement->popupOwner) {
      return false;
    }
    if (placement->popupOwner == owner) {
      return true;
    }
    window = placement->popupOwner;
  }
  return false;
}

uint32_t Seat::windowAt(int32_t x, int32_t y) const {
  if (withheld_ || x < 0 || y < 0) {
    return 0;
  }

  auto point = Rectangle{x, y, 1, 1};
  for (auto index = windows_.size(); index > 0; --index) {
    const auto &placement = windows_[index - 1];
    if (!placement.shown().meet(point).empty()) {
      return placement.window;
    }
  }

  return 0;
}

Part Seat::partAt(uint32_t window, int32_t x, int32_t y, uint32_t *tab) const {
  const auto *placement = placementOf(window);
  if (placement == nullptr) {
    return Part::kNone;
  }

  return placement->frame == placement->content
             ? Part::kContent
             : chrome_.hit(placement->frame, x, y, tabsOf(*placement), tab, placement->dialog);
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
  case Part::kMenu:
  case Part::kClose:
  case Part::kFullScreen:
  case Part::kFloat:
    break;
  }
  return icons::cursors::kArrow;
}

Part Seat::part() const { return grabbed_ ? grab_ : partAt(pointing_.window, x_, y_); }

Seat::Captioned Seat::captioned() const {
  const auto *placement = placementOf(pointing_.window);
  if (!placement || !placed_ || grabbed_ || relativeOwner_ || drag_.source ||
      source_ != PointerSource::kMouse) {
    return {};
  }
  uint32_t tab = 0;
  auto part = partAt(placement->window, x_, y_, &tab);
  if (part != Part::kCaption && part != Part::kMenu) {
    return {};
  }
  return {tab < placement->tabs.size() ? placement->tabs[tab] : placement->window,
          chrome_.tabOf(placement->frame, tabsOf(*placement), tab)};
}

uint32_t Seat::underCursor() const {
  return source_ == PointerSource::kMouse ? under() : windowAt(cursorX_, cursorY_);
}

Part Seat::partUnderCursor() const {
  return source_ == PointerSource::kMouse ? part() : partAt(underCursor(), cursorX_, cursorY_);
}

void Seat::repoint() {
  pointing_.window = windowAt(x_, y_);

  // Only buttons. Pointing at a border or caption changes nothing drawn, so the frame need not be
  // told.
  uint32_t tab = 0;
  auto part = partAt(pointing_.window, x_, y_, &tab);
  pointing_.hovered = isButton(part) ? part : Part::kNone;
  pointing_.tab = isButton(part) ? tab : 0;
}

uint32_t Seat::insideOf(int32_t x, int32_t y) const {
  auto window = windowAt(x, y);
  const auto *placement = placementOf(window);
  if (placement == nullptr) {
    return 0;
  }

  auto point = Rectangle{x, y, 1, 1};
  return placement->content.meet(point).empty() ? 0 : window;
}

void Seat::localTo(const Placement &placement, Event &event) const {
  auto scale = placement.scale ? placement.scale : kUnitScale;
  auto local = [scale](int32_t pixel, int32_t &unit, int16_t &past) {
    unit = static_cast<int32_t>((static_cast<int64_t>(pixel) * kUnitScale) / scale);
    past = static_cast<int16_t>(pixel - window::pixelsAt(unit, scale));
  };
  local(x_ - static_cast<int32_t>(placement.content.x), event.x, event.pastX);
  local(y_ - static_cast<int32_t>(placement.content.y), event.y, event.pastY);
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
  if (const auto *placement = placementOf(window)) {
    localTo(*placement, event);
  }

  into.push_back({window, event});
}

void Seat::refocus(uint32_t window, std::vector<Delivery> &into) {
  if (focus_ == window) {
    return;
  }

  if (relativeOwner_) {
    setRelativePointer(relativeOwner_, false, into);
  }
  blockedCapture_ = 0;
  if (keyboardOwner_) {
    setKeyboardCapture(keyboardOwner_, false, into);
  }
  blockedKeyboard_ = 0;

  auto tell = [&into](uint32_t to, Input kind) {
    Event event;
    event.kind = kind;
    into.push_back({to, event});
  };

  // One that borrows the keyboard leaves the window it borrows it from thinking it has the focus,
  // which is true again once the borrower goes. It hears that it lost it only if another window has
  // it then.
  auto lent = std::exchange(lender_, 0);
  const auto *next = placementOf(window);
  if (focus_ && next && next->lender == focus_) {
    lender_ = focus_;
    for (auto code : held_) {
      Event event;
      event.kind = Input::kKey;
      event.code = code;
      event.action = kKeyRelease;
      into.push_back({focus_, event});
    }
  } else if (focus_) {
    tell(focus_, Input::kUnfocused);
  }
  if (lent && lent != window) {
    tell(lent, Input::kUnfocused);
  }

  held_.clear();
  focus_ = window;

  if (focus_ && focus_ != lent) {
    tell(focus_, Input::kFocused);
  }
}

void Seat::place(std::vector<Placement> windows, std::vector<Delivery> &into, uint32_t successor,
                 const Rectangle &within) {
  windows_ = std::move(windows);
  if (relativeOwner_) {
    auto *owner = placementOf(relativeOwner_);
    if (!owner || owner->modal) {
      setRelativePointer(relativeOwner_, false, into);
    }
  }
  if (keyboardOwner_) {
    auto *owner = placementOf(keyboardOwner_);
    if (!owner || owner->modal) {
      setKeyboardCapture(keyboardOwner_, false, into);
    }
  }

  // Keyboard focus stays put. Re-laying out windows (one arriving or leaving, a divider moving) is
  // not a user choosing another window, so focus changes only if its window has gone. Then it moves
  // to the successor the caller named, or the newest remaining window within the area given, since
  // windows on screen with none focused would swallow every key.
  if (focus_ == 0 || placementOf(focus_) == nullptr) {
    if (const auto *named = placementOf(successor); !named || named->aside()) {
      auto takes = [&within](const Placement &placement) {
        return !placement.aside() && (within.empty() || !placement.shown().meet(within).empty());
      };
      auto newest =
          std::find_if(windows_.rbegin(), windows_.rend(), [&takes](const Placement &placement) {
            return takes(placement) && !placement.panel;
          });
      if (newest == windows_.rend()) {
        newest = std::find_if(windows_.rbegin(), windows_.rend(), takes);
      }
      successor = newest == windows_.rend() ? 0 : newest->window;
    }
    refocus(successor, into);
  }

  // A grab on a departed window ends with the window, so a later release is not treated as a click
  // on nothing.
  if (grabbed_ && placementOf(grabbed_) == nullptr) {
    grabbed_ = 0;
    grab_ = Part::kNone;
    dragging_ = false;
  }

  // Pointer focus follows the pointer. A window that moved out from under a stationary pointer
  // counts as a leave. A grab holds focus in place: a dragged window moves out from under the
  // pointer every frame, and that is not leaving it.
  if (placed_ && !grabbed_ && !relativeOwner_ && !drag_.source) {
    repoint();
    enter(insideOf(x_, y_), into);
  }

  // A drag follows the content under the pointer the same way: a target that went, or moved away,
  // hears it leave, and what took its place hears it come.
  if (drag_.source) {
    retarget(false, into);
  }
}

bool Seat::setRelativePointer(uint32_t window, bool enabled, std::vector<Delivery> &into) {
  if (!enabled) {
    if (relativeOwner_ != window) {
      return true;
    }
    relativeOwner_ = 0;
    suppressHeld();
    Event event;
    event.kind = Input::kCaptureChanged;
    into.push_back({window, event});
    if (placed_) {
      repoint();
      enter(insideOf(x_, y_), into);
    }
    return true;
  }
  auto *owner = placementOf(window);
  if (!owner || owner->modal || focus_ != window || blockedCapture_ == window || drag_.source ||
      withheld_ || (grabbed_ && (grabbed_ != window || grab_ != Part::kContent))) {
    return false;
  }
  if (relativeOwner_ == window) {
    return true;
  }
  suppressHeld();
  grabbed_ = 0;
  grab_ = Part::kNone;
  dragging_ = false;
  leave(into);
  pointing_ = {};
  relativeOwner_ = window;
  Event event;
  event.kind = Input::kCaptureChanged;
  event.captured = true;
  into.push_back({window, event});
  return true;
}

void Seat::releasePointer(std::vector<Delivery> &into) {
  if (relativeOwner_) {
    blockedCapture_ = relativeOwner_;
    setRelativePointer(relativeOwner_, false, into);
  }
}

bool Seat::withholdPointer(std::vector<Delivery> &into) {
  if (holding() || grabbed_ || drag_.source || relativeOwner_) {
    return false;
  }
  withheld_ = true;
  leave(into);
  pointing_ = {};
  return true;
}

void Seat::returnPointer(std::vector<Delivery> &into) {
  if (!withheld_) {
    return;
  }
  withheld_ = false;
  suppressHeld();
  if (placed_ && !relativeOwner_) {
    repoint();
    enter(insideOf(x_, y_), into);
  }
}

bool Seat::setKeyboardCapture(uint32_t window, bool enabled, std::vector<Delivery> &into) {
  if (!enabled) {
    if (keyboardOwner_ != window) {
      return true;
    }
    keyboardOwner_ = 0;
    Event event;
    event.kind = Input::kKeyboardCaptureChanged;
    into.push_back({window, event});
    return true;
  }
  auto *owner = placementOf(window);
  if (!owner || owner->modal || focus_ != window || blockedKeyboard_ == window) {
    return false;
  }
  if (keyboardOwner_ == window) {
    return true;
  }
  keyboardOwner_ = window;
  Event event;
  event.kind = Input::kKeyboardCaptureChanged;
  event.captured = true;
  into.push_back({window, event});
  return true;
}

void Seat::releaseKeyboard(std::vector<Delivery> &into) {
  if (keyboardOwner_) {
    blockedKeyboard_ = keyboardOwner_;
    setKeyboardCapture(keyboardOwner_, false, into);
  }
}

Gesture Seat::pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
                      int32_t scrollVertical, int32_t scrollHorizontal, std::vector<Delivery> &into,
                      ScrollPhase scrollPhase, PointerSource source) {
  Gesture gesture;
  bool dismissedPopup = false;
  // A phase that ends a scroll is news without any distance.
  bool scrolls = scrollVertical || scrollHorizontal || scrollPhase == ScrollPhase::kEnded ||
                 scrollPhase == ScrollPhase::kMomentumEnded;
  // The rest of a scroll that has begun, which goes where it began, wherever the pointer is.
  auto latched =
      scrolls && scrollPhase != ScrollPhase::kWheel && scrollPhase != ScrollPhase::kBegan;

  // While the device that has the pointer holds a button, the other kind's presses reach no one,
  // and a captured pointer hears both.
  auto waits = source != source_ && buttonsOf(source_).held && !relativeOwner_;
  auto &own = buttonsOf(source);
  if (button && button < 32) {
    auto bit = uint32_t{1} << button;
    if (action == kPress) {
      own.held |= bit;
      if (waits) {
        own.suppressed |= bit;
      }
    } else {
      own.held &= ~bit;
    }
    if (own.suppressed & bit) {
      if (action == kRelease) {
        own.suppressed &= ~bit;
      }
      button = 0;
    }
  }
  if (waits) {
    // A mouse still moves the cursor, and a scroll goes on where it began.
    if (source == PointerSource::kMouse && move(motion, x, y, cursorX_, cursorY_)) {
      cursorPlaced_ = true;
    }
    if (!latched || !scrolling_) {
      return gesture;
    }
    motion = kMotionNone;
    button = 0;
  }
  if (relativeOwner_) {
    Event event;
    if (motion == kMotionRelative && (x || y)) {
      event.kind = Input::kRelativeMotion;
      event.dx = x;
      event.dy = y;
      into.push_back({relativeOwner_, event});
    }
    if (button) {
      event = {};
      event.kind = Input::kButton;
      event.code = button;
      event.action = action;
      into.push_back({relativeOwner_, event});
    }
    if (scrolls) {
      event = {};
      event.kind = Input::kScroll;
      event.scrollVertical = scrollVertical;
      event.scrollHorizontal = scrollHorizontal;
      event.scrollPhase = scrollPhase;
      into.push_back({relativeOwner_, event});
    }
    return gesture;
  }
  auto was = x_;
  auto wasY = y_;

  // A mouse takes the pointer back from a finger, at the cursor, as it moves, presses or starts a
  // scroll. A finger takes it only by moving it, to where it touched.
  if (source == PointerSource::kMouse && source_ != source && !waits &&
      (motion != kMotionNone || button || (scrolls && !latched))) {
    x_ = cursorX_;
    y_ = cursorY_;
    placed_ = cursorPlaced_;
    source_ = source;
  }
  if (motion != kMotionNone) {
    if (!move(motion, x, y, x_, y_)) {
      return gesture;
    }
    placed_ = true;
    source_ = source;
  }
  if (source_ == PointerSource::kMouse) {
    cursorX_ = x_;
    cursorY_ = y_;
    cursorPlaced_ = placed_;
  }

  if (!placed_) {
    // A button or wheel event before the pointer has reported a position. There is nowhere to send
    // it, since the position determines the window.
    return gesture;
  }
  // A drag of content owns the pointer until its release: the content under it hears the drag
  // rather than the pointer, and the release drops it there.
  if (drag_.source) {
    retarget(x_ != was || y_ != wasY, into);
    if (scrolls && drag_.target) {
      if (const auto *placement = placementOf(drag_.target)) {
        Event event;
        event.kind = Input::kScroll;
        localTo(*placement, event);
        event.scrollVertical = scrollVertical;
        event.scrollHorizontal = scrollHorizontal;
        event.scrollPhase = scrollPhase;
        into.push_back({drag_.target, event});
      }
    }
    if (button == kLeftButton && action == kRelease) {
      gesture.dragEnded = true;
      const auto *placement = drag_.target ? placementOf(drag_.target) : nullptr;
      if (placement && drag_.accepted) {
        Event event;
        event.kind = Input::kDrop;
        localTo(*placement, event);
        event.dragAction = drag_.accepted;
        into.push_back({drag_.target, event});
        gesture.dropTarget = drag_.target;
        gesture.dropAction = drag_.accepted;
        endDrag(drag_.accepted, into);
      } else {
        cancelDrag(into);
      }
    }
    return gesture;
  }

  if (button == kLeftButton && action == kPress && insideOf(x_, y_) == blockedCapture_) {
    blockedCapture_ = 0;
  }
  if (button == kLeftButton && action == kPress && insideOf(x_, y_) == blockedKeyboard_) {
    blockedKeyboard_ = 0;
  }

  // A button held on a frame is a drag, and the pointer belongs to that frame until release,
  // wherever it goes, since most of an edge drag happens outside the window.
  //
  // A caption held and moved is a window being dragged, once it has gone far enough that a click
  // that wobbled is still a click.
  if (grabbed_ && grab_ != Part::kContent) {
    gesture.window = grabbed_;

    if (grab_ == Part::kCaption) {
      auto across = static_cast<uint32_t>(x_ > grabX_ ? x_ - grabX_ : grabX_ - x_);
      auto down = static_cast<uint32_t>(y_ > grabY_ ? y_ - grabY_ : grabY_ - y_);
      dragging_ |= across >= threshold_ || down >= threshold_;
      if (dragging_) {
        if (grabTab_ < grabWindows_.size()) {
          gesture.window = grabWindows_[grabTab_];
        }
        gesture.moving = true;
        gesture.x = x_;
        gesture.y = y_;
        gesture.left = static_cast<int32_t>(grabFrame_.x) + (x_ - grabX_);
        gesture.top = static_cast<int32_t>(grabFrame_.y) + (y_ - grabY_);
      }
    }

    // A held caption button follows the pointer: it releases visually when the pointer leaves and
    // presses again when it returns, so the user can see a press being cancelled before releasing.
    uint32_t tab = 0;
    auto over = isButton(grab_) &&
                chrome_.hit(grabFrame_, x_, y_, grabTabs_, &tab, grabDialog_) == grab_ &&
                tab == grabTab_;
    pointing_.pressed = over ? grab_ : Part::kNone;

    if (resizes(grab_)) {
      // Where the grabbed edges have reached, keeping the offset at which the pointer grabbed them
      // so the edge does not jump to the pointer on the first report.
      gesture.dragged = true;
      gesture.grip = grab_;
      gesture.x = static_cast<int32_t>(movesLeftEdge(grab_) ? grabFrame_.x : grabFrame_.right()) +
                  (x_ - grabX_);
      gesture.y = static_cast<int32_t>(movesTopEdge(grab_) ? grabFrame_.y : grabFrame_.bottom()) +
                  (y_ - grabY_);
    }

    // The left button ends a frame's grab; any button ends a press held from a window with a
    // dialog.
    if (button && action == kRelease && (button == kLeftButton || grab_ == Part::kNone)) {
      // A button fires only if released over the button it was pressed on, as in Windows 2000,
      // which lets a press be cancelled. Each button acts on the window of its own tab.
      gesture.closed = grab_ == Part::kClose && over;
      gesture.fullScreen = grab_ == Part::kFullScreen && over;
      gesture.floated = grab_ == Part::kFloat && over;
      if ((gesture.closed || gesture.fullScreen || gesture.floated) &&
          grabTab_ < grabWindows_.size()) {
        gesture.window = grabWindows_[grabTab_];
      }
      gesture.dropped = dragging_;
      gesture.moving = false;
      dragging_ = false;
      pointing_.pressed = Part::kNone;
      grabbed_ = 0;
      grab_ = Part::kNone;

      // The drag is over, so the pointer is simply over whatever is under it again, which is the
      // button it was released on, if any.
      repoint();
    }

    return gesture;
  }

  if (!grabbed_) {
    repoint();
    enter(insideOf(x_, y_), into);

    // A press anywhere but the content belongs to the frame: it grabs the pointer and nothing
    // reaches the client.
    // A window with a dialog open is pressed through to the dialog. The press is held, so its
    // release reaches no one either.
    const auto *pressed = placementOf(pointing_.window);
    if (button && action == kPress && pressed && pressed->modal) {
      gesture.attention = pressed->modal;
      refocus(pressed->modal, into);
      grabbed_ = pointing_.window;
      grab_ = Part::kNone;
      pointing_.hovered = Part::kNone;
      return gesture;
    }

    // Any button's press focuses the window, so a secondary press can open a context menu in one
    // that did not have focus, unless it takes no keyboard, which the press raises instead. Only
    // the left button acts on the frame.
    auto aside = pressed && pressed->aside();
    if (button && action == kPress && aside) {
      gesture.pressed = pointing_.window;
    }
    if (button && button != kLeftButton && action == kPress && pointing_.window && !aside) {
      refocus(pointing_.window, into);
    }

    if (button == kLeftButton && action == kPress && pointing_.window) {
      uint32_t tab = 0;
      auto part = partAt(pointing_.window, x_, y_, &tab);
      const auto *placement = placementOf(pointing_.window);

      // A press on another tab's caption or icon shows that tab, which takes focus in place of the
      // window pressed. Selected on the press, as tabs are elsewhere, rather than on the release
      // that acts a button.
      auto chosen = pointing_.window;
      if ((part == Part::kCaption || part == Part::kMenu) && tab < placement->tabs.size() &&
          placement->tabs[tab] != pointing_.window) {
        chosen = placement->tabs[tab];
        gesture.selected = chosen;
      }

      // Wherever it landed, and first: pressing a window selects it, including its border and
      // caption.
      // Only a window whose popups the press closes, which a press on a popup does not: a
      // submenu stays open while its menu is pressed, for the client to close.
      dismissedPopup = (part == Part::kContent || part == Part::kMenu) && !placement->popupOwner &&
                       ownsPopup(chosen, focus_);
      if (!placement->aside()) {
        refocus(chosen, into);
      }

      // The grab and the frame state follow the window that will be shown, since the one pressed
      // is about to be hidden and a grab on an unplaced window ends.
      pointing_.window = chosen;

      if (part != Part::kContent && part != Part::kNone) {
        grabbed_ = chosen;
        grab_ = part;
        grabTab_ = tab;
        grabTabs_ = tabsOf(*placement);
        grabDialog_ = placement->dialog;
        grabWindows_ = placement->tabs;
        grabX_ = x_;
        grabY_ = y_;
        grabFrame_ = placement->frame;

        gesture.window = grabbed_;

        // The icon asks for the menu on the press, as a menu opens, and its release reaches no
        // one. A press that closed the window's popup says so, so the menu stays closed.
        if (part == Part::kMenu) {
          gesture.menu = true;
          gesture.dismissedPopup = dismissedPopup;
        }

        // Pressed rather than hovered, which draws differently.
        pointing_.hovered = Part::kNone;
        pointing_.pressed = isButton(part) ? part : Part::kNone;
        pointing_.tab = isButton(part) ? tab : 0;
        return gesture;
      }

      if (part == Part::kContent) {
        grabbed_ = pointing_.window;
        grab_ = Part::kContent;
      }
    }
  }

  // From here the event belongs to the client. A grab on the content keeps it there after the
  // pointer leaves, so a drag that began inside a window stays that window's until release.
  if (grabbed_ && grab_ == Part::kContent && button == kLeftButton && action == kRelease) {
    grabbed_ = 0;
    grab_ = Part::kNone;
  }

  // The rest of a touchpad's scroll goes where it began, and none of it anywhere else: a window
  // that has gone hears no more of it.
  if (scrolls && scrollPhase != ScrollPhase::kWheel && scrollPhase != ScrollPhase::kBegan &&
      scrolling_ && scrolling_ != over_) {
    if (const auto *latched = placementOf(scrolling_)) {
      Event event;
      event.kind = Input::kScroll;
      localTo(*latched, event);
      event.scrollVertical = scrollVertical;
      event.scrollHorizontal = scrollHorizontal;
      event.scrollPhase = scrollPhase;
      into.push_back({scrolling_, event});
    }
    if (scrollPhase == ScrollPhase::kMomentumEnded) {
      scrolling_ = 0;
    }
    scrolls = false;
  }

  const auto *placement = over_ ? placementOf(over_) : nullptr;
  if (placement == nullptr) {
    return gesture;
  }

  // Motion first, so a button event reaches a window that already knows where the pointer is.
  if (x_ != was || y_ != wasY) {
    Event event;
    event.kind = Input::kMotion;
    localTo(*placement, event);
    into.push_back({over_, event});
  }

  if (button) {
    Event event;
    event.kind = Input::kButton;
    localTo(*placement, event);
    event.code = button;
    event.action = action;
    event.dismissedPopup = dismissedPopup;
    into.push_back({over_, event});
  }

  if (scrolls) {
    Event event;
    event.kind = Input::kScroll;
    localTo(*placement, event);
    event.scrollVertical = scrollVertical;
    event.scrollHorizontal = scrollHorizontal;
    event.scrollPhase = scrollPhase;
    into.push_back({over_, event});
    if (scrollPhase == ScrollPhase::kBegan) {
      scrolling_ = over_;
    } else if (scrollPhase == ScrollPhase::kMomentumEnded) {
      scrolling_ = 0;
    }
  }

  return gesture;
}

bool Seat::startDrag(uint32_t window, uint8_t actions, std::vector<std::string> formats,
                     std::vector<Delivery> &into) {
  actions &= window::kDragActions;
  if (!actions || !canDrag(window)) {
    return false;
  }

  // The press that began it is the drag's now: its release drops, and reaches no one as a button.
  grabbed_ = 0;
  grab_ = Part::kNone;
  dragging_ = false;
  leave(into);
  pointing_ = {};

  drag_ = {};
  drag_.source = window;
  drag_.offered = actions;
  drag_.actions = window::narrowDrag(actions, shift_, control_);
  drag_.formats = std::move(formats);
  retarget(false, into);
  return true;
}

void Seat::retarget(bool moved, std::vector<Delivery> &into) {
  auto window = placed_ ? insideOf(x_, y_) : 0;
  const auto *placement = window ? placementOf(window) : nullptr;

  // A window with a dialog over it takes no presses, and no drops either.
  if (placement && placement->modal) {
    window = 0;
    placement = nullptr;
  }

  if (window != drag_.target) {
    if (drag_.target) {
      Event event;
      event.kind = Input::kDragLeave;
      into.push_back({drag_.target, event});
    }
    drag_.target = window;
    drag_.accepted = 0;
    if (placement) {
      Event event;
      event.kind = Input::kDragEnter;
      localTo(*placement, event);
      event.dragActions = drag_.actions;
      event.formats = drag_.formats;
      into.push_back({window, event});
    }
    return;
  }

  if (moved && placement) {
    Event event;
    event.kind = Input::kDragMotion;
    localTo(*placement, event);
    event.dragActions = drag_.actions;
    into.push_back({window, event});
  }
}

bool Seat::acceptDrag(uint32_t window, uint8_t action) {
  if (!drag_.source || !window || window != drag_.target ||
      (action && (!window::singleDrag(action) || !(action & drag_.actions)))) {
    return false;
  }
  drag_.accepted = action;
  return true;
}

void Seat::dragModifiers(bool shift, bool control, std::vector<Delivery> &into) {
  shift_ = shift;
  control_ = control;
  if (!drag_.source) {
    return;
  }

  auto actions = window::narrowDrag(drag_.offered, shift, control);
  if (actions == drag_.actions) {
    return;
  }
  drag_.actions = actions;
  if (!(drag_.accepted & actions)) {
    drag_.accepted = 0;
  }

  // Where it already is, offered something else, so the target answers again.
  if (const auto *placement = drag_.target ? placementOf(drag_.target) : nullptr) {
    Event event;
    event.kind = Input::kDragMotion;
    localTo(*placement, event);
    event.dragActions = actions;
    into.push_back({drag_.target, event});
  }
}

void Seat::cancelDrag(std::vector<Delivery> &into) {
  if (!drag_.source) {
    return;
  }
  if (drag_.target) {
    Event event;
    event.kind = Input::kDragLeave;
    into.push_back({drag_.target, event});
  }
  endDrag(window::kDragNone, into);
}

void Seat::endDrag(uint8_t action, std::vector<Delivery> &into) {
  Event event;
  event.kind = Input::kDragEnded;
  event.dragAction = action;
  into.push_back({drag_.source, event});
  drag_ = {};

  // A drag canceled while the button is down still owns its release, which reaches no one.
  suppressHeld();

  // The pointer is simply over whatever is under it again.
  if (placed_ && !relativeOwner_) {
    repoint();
    enter(insideOf(x_, y_), into);
  }
}

void Seat::focusOn(uint32_t window, std::vector<Delivery> &into) {
  if (const auto *placement = placementOf(window);
      window != 0 && (placement == nullptr || placement->keyless)) {
    return;
  }

  refocus(window, into);
}

void Seat::key(uint16_t code, uint8_t action, std::string_view text, std::vector<Delivery> &into) {
  if (!focus_) {
    return;
  }

  if (action == kKeyRelease) {
    std::erase(held_, code);
  } else if (std::ranges::find(held_, code) == held_.end()) {
    held_.push_back(code);
  }

  Event event;
  event.kind = Input::kKey;
  event.code = code;
  event.action = action;
  event.text = text;
  into.push_back({focus_, event});
}
} // namespace desktop::compositor
