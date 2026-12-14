/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Touchscreen gestures
 *   Desktop Compositor
 **********************************************************/
#include "touchscreen.h"

#include <algorithm>
#include <cmath>

namespace desktop::compositor {
namespace {
// pointer.capnp's Button and ButtonAction.
constexpr uint16_t kLeft = 1;
constexpr uint16_t kRight = 2;
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;

// How far a finger may move and still be tapping or holding still, and how far fingers move before
// they scroll.
constexpr double kSlop = 2.0;

// A finger held still this long presses. Until then, moving scrolls, and a second finger landing
// makes the touch a two-finger one, with nothing pressed.
constexpr uint64_t kHold = 300 * 1000;

// Two fingers down and up within this time, without scrolling, right click.
constexpr uint64_t kTwoFingerTap = 250 * 1000;

// A tap this soon after another and this near it clicks where the other did, within the distance
// the native toolkit counts clicks together over (library/ui/input.cpp).
constexpr uint64_t kDoubleTapTime = 500 * 1000;
constexpr double kDoubleTapTravel = 5.0;

// How far the native toolkit moves content per wheel detent (library/ui/README.md), so that
// scrolling there keeps content under the fingers.
constexpr double kLogicalPerDetent = 40.0;

// For a surface that gives no physical size: a logical unit taken as a 96th of an inch.
constexpr double kMillimetersPerLogical = 25.4 / 96;
} // namespace

TouchscreenGestures::TouchscreenGestures(const TouchscreenSurface &surface) : surface_(surface) {
  if (surface.width && surface.widthMicrometers) {
    millimetersPerUnitX_ = surface.widthMicrometers / 1000.0 / surface.width;
  }
  if (surface.height && surface.heightMicrometers) {
    millimetersPerUnitY_ = surface.heightMicrometers / 1000.0 / surface.height;
  }
}

void TouchscreenGestures::configure(const TouchscreenScale &scale) {
  scale_ = scale;
  if (!surface_.width || !surface_.widthMicrometers) {
    millimetersPerUnitX_ = scale.logicalPerUnitX * kMillimetersPerLogical;
  }
  if (!surface_.height || !surface_.heightMicrometers) {
    millimetersPerUnitY_ = scale.logicalPerUnitY * kMillimetersPerLogical;
  }
}

const TouchscreenGestures::Finger *TouchscreenGestures::find(uint32_t identifier) const {
  auto found = std::find_if(fingers_.begin(), fingers_.end(),
                            [&](const Finger &finger) { return finger.identifier == identifier; });
  return found == fingers_.end() ? nullptr : &*found;
}

double TouchscreenGestures::millimeters(int32_t dx, int32_t dy) const {
  return std::hypot(dx * millimetersPerUnitX_, dy * millimetersPerUnitY_);
}

TouchPointer TouchscreenGestures::at(int32_t x, int32_t y) {
  pointerX_ = x;
  pointerY_ = y;
  return {.moves = true, .x = x, .y = y};
}

std::vector<TouchPointer> TouchscreenGestures::frame(const TouchscreenFrame &frame) {
  std::vector<TouchPointer> output;

  // The fingers down now. A contact the device once judged not to be a finger stays ignored until
  // it lifts, even if the device changes its mind.
  std::erase_if(palms_, [&](uint32_t identifier) {
    return std::none_of(frame.contacts.begin(), frame.contacts.end(), [&](const auto &contact) {
      return contact.touching && contact.identifier == identifier;
    });
  });
  std::vector<Finger> down;
  auto landed = false;
  auto judged = false;
  for (const auto &contact : frame.contacts) {
    if (!contact.touching) {
      continue;
    }
    if (!contact.finger &&
        std::find(palms_.begin(), palms_.end(), contact.identifier) == palms_.end()) {
      palms_.push_back(contact.identifier);
      judged = judged || find(contact.identifier);
    }
    if (std::find(palms_.begin(), palms_.end(), contact.identifier) != palms_.end()) {
      continue;
    }
    Finger finger = {contact.identifier, contact.x, contact.y, contact.x, contact.y};
    if (const auto *was = find(contact.identifier)) {
      finger.startX = was->startX;
      finger.startY = was->startY;
    } else {
      landed = true;
    }
    down.push_back(finger);
  }
  fingers_ = std::move(down);

  // A finger landing stops coasting. The touch it starts can scroll on, and does nothing else.
  if (landed && momentum_.coasting()) {
    momentum_.stop();
    output.push_back({.scrollPhase = ScrollPhase::kMomentumEnded});
    tapping_ = false;
    caught_ = true;
    if (mode_ != Mode::kIdle) {
      mode_ = Mode::kInert;
    }
  }

  // A finger the device judges not to be one after all ends the touch it was part of, as though it
  // had never been: no tap, and no more scrolling.
  if (judged && (mode_ != Mode::kIdle) && (mode_ != Mode::kInert)) {
    auto ended = cancel();
    output.insert(output.end(), ended.begin(), ended.end());
    mode_ = Mode::kInert;
  }

  if (fingers_.empty()) {
    lifted(frame.arrived, output);
    return output;
  }

  switch (mode_) {
  case Mode::kIdle:
    land(frame, output);
    break;

  case Mode::kPending:
    if (!find(pointing_) || (fingers_.size() > 2)) {
      mode_ = Mode::kInert;
    } else if (fingers_.size() == 2) {
      startTwo();
    } else if (const auto *finger = find(pointing_);
               millimeters(finger->x - finger->startX, finger->y - finger->startY) > kSlop) {
      // Moving before it presses scrolls, starting with all of the way it has come.
      startScroll(finger->startX, finger->startY);
      mode_ = Mode::kOne;
      follow(frame, finger->x, finger->y, output);
    } else if (!caught_ && (frame.arrived >= landed_ + kHold)) {
      press(output);
    }
    break;

  case Mode::kPressed:
    // Other fingers landing while one holds the button change nothing. A finger held until it
    // pressed stays where it pressed until it moves farther than a tap may.
    if (const auto *finger = find(pointing_)) {
      if (!dragging_ &&
          (millimeters(finger->x - finger->startX, finger->y - finger->startY) > kSlop)) {
        dragging_ = true;
      }
      if (dragging_ && ((finger->x != pointerX_) || (finger->y != pointerY_))) {
        output.push_back(at(finger->x, finger->y));
      }
    } else {
      output.push_back({.button = kLeft, .action = kRelease});
      mode_ = Mode::kInert;
    }
    break;

  case Mode::kOne:
    // Other fingers landing while one scrolls change nothing.
    if (const auto *finger = find(pointing_)) {
      follow(frame, finger->x, finger->y, output);
    } else {
      if (scrolling_) {
        momentum_.release();
        endScroll(momentum_.coasting(), output);
      }
      mode_ = Mode::kInert;
    }
    break;

  case Mode::kTwo:
    if (landed || (fingers_.size() > 2)) {
      // A third finger ends the gesture without a click.
      if (scrolling_) {
        endScroll(false, output);
      }
      tapping_ = false;
      mode_ = Mode::kInert;
    } else if (!find(pointing_) || !find(second_)) {
      // One of the two lifting ends a scroll, which coasts on if it was a flick. A two-finger
      // tap's fingers rarely lift together, so it is still a tap.
      if (scrolling_) {
        momentum_.release();
        endScroll(momentum_.coasting(), output);
      }
      mode_ = Mode::kInert;
    } else {
      moveTwo(frame, output);
    }
    break;

  case Mode::kInert:
    // A finger landing after one of a two-finger tap's has lifted makes it something else.
    if (landed) {
      tapping_ = false;
    }
    break;
  }
  return output;
}

void TouchscreenGestures::land(const TouchscreenFrame &frame, std::vector<TouchPointer> &output) {
  const auto &finger = fingers_.front();
  pointing_ = finger.identifier;
  landed_ = frame.arrived;
  landX_ = finger.x;
  landY_ = finger.y;
  if (tapped_ && (frame.arrived >= tapped_) && (frame.arrived - tapped_ <= kDoubleTapTime) &&
      (millimeters(finger.x - tapX_, finger.y - tapY_) <= kDoubleTapTravel)) {
    landX_ = tapX_;
    landY_ = tapY_;
  }
  output.push_back(at(landX_, landY_));

  tapping_ = false;
  dragging_ = false;
  scrolled_ = false;
  scrolling_ = false;
  mode_ = Mode::kPending;
  if (fingers_.size() == 2) {
    startTwo();
  } else if (fingers_.size() > 2) {
    mode_ = Mode::kInert;
  }
}

void TouchscreenGestures::press(std::vector<TouchPointer> &output) {
  auto pressed = at(landX_, landY_);
  pressed.button = kLeft;
  pressed.action = kPress;
  output.push_back(pressed);
  mode_ = Mode::kPressed;
}

void TouchscreenGestures::startTwo() {
  for (const auto &finger : fingers_) {
    if (finger.identifier != pointing_) {
      second_ = finger.identifier;
    }
  }
  const auto *first = find(pointing_);
  const auto *second = find(second_);
  startScroll((first->x + second->x) / 2.0, (first->y + second->y) / 2.0);
  tapping_ = !caught_;
  mode_ = Mode::kTwo;
}

void TouchscreenGestures::startScroll(double x, double y) {
  middleX_ = x;
  middleY_ = y;
  scrolled_ = false;
  scrolling_ = false;
  pendingScrollX_ = 0;
  pendingScrollY_ = 0;
  scrollRemainderX_ = 0;
  scrollRemainderY_ = 0;
  momentum_.clear();
}

void TouchscreenGestures::moveTwo(const TouchscreenFrame &frame,
                                  std::vector<TouchPointer> &output) {
  const auto *first = find(pointing_);
  const auto *second = find(second_);
  if (millimeters(first->x - first->startX, first->y - first->startY) > kSlop ||
      millimeters(second->x - second->startX, second->y - second->startY) > kSlop) {
    tapping_ = false;
  }

  // The point midway between them.
  follow(frame, (first->x + second->x) / 2.0, (first->y + second->y) / 2.0, output);
}

void TouchscreenGestures::follow(const TouchscreenFrame &frame, double x, double y,
                                 std::vector<TouchPointer> &output) {
  // In millimeters moved.
  auto dx = (x - middleX_) * millimetersPerUnitX_;
  auto dy = (y - middleY_) * millimetersPerUnitY_;
  middleX_ = x;
  middleY_ = y;
  if (scrolled_) {
    // Still frames count too, so fingers that stop before they lift do not flick.
    momentum_.moved(frame.time, dx, dy);
  }
  if (!dx && !dy) {
    return;
  }

  if (!scrolled_) {
    // Fingers resting for a tap are never quite still, so scrolling waits until they have moved
    // farther than a tap may, and then starts with all of it. One finger has already.
    pendingScrollX_ += dx;
    pendingScrollY_ += dy;
    if (std::hypot(pendingScrollX_, pendingScrollY_) <= kSlop) {
      return;
    }
    scrolled_ = true;
    tapping_ = false;
    dx = pendingScrollX_;
    dy = pendingScrollY_;
    momentum_.moved(frame.time, dx, dy);
  }
  if (scroll(dx, dy, scrolling_ ? ScrollPhase::kChanged : ScrollPhase::kBegan, output)) {
    scrolling_ = true;
  }
}

bool TouchscreenGestures::scroll(double dx, double dy, ScrollPhase phase,
                                 std::vector<TouchPointer> &output) {
  if (!millimetersPerUnitX_ || !millimetersPerUnitY_) {
    return false;
  }

  // Content follows the fingers. Detents are positive away from the user and to the right, the way
  // a wheel turns, so fingers moving down, which bring what is above into view, scroll up, away.
  auto logicalX = dx / millimetersPerUnitX_ * scale_.logicalPerUnitX;
  auto logicalY = dy / millimetersPerUnitY_ * scale_.logicalPerUnitY;
  scrollRemainderY_ += logicalY * kScrollDetent / kLogicalPerDetent;
  scrollRemainderX_ -= logicalX * kScrollDetent / kLogicalPerDetent;
  auto vertical = static_cast<int32_t>(scrollRemainderY_);
  auto horizontal = static_cast<int32_t>(scrollRemainderX_);
  scrollRemainderY_ -= vertical;
  scrollRemainderX_ -= horizontal;
  if (!vertical && !horizontal) {
    return false;
  }
  // A scroll begins where the first finger landed, wherever a mouse has taken the pointer since.
  auto report = phase == ScrollPhase::kBegan ? at(landX_, landY_) : TouchPointer{};
  report.scrollVertical = vertical;
  report.scrollHorizontal = horizontal;
  report.scrollPhase = phase;
  output.push_back(report);
  return true;
}

void TouchscreenGestures::endScroll(bool coasts, std::vector<TouchPointer> &output) {
  scrolling_ = false;
  output.push_back({.scrollPhase = ScrollPhase::kEnded});
  if (!coasts) {
    output.push_back({.scrollPhase = ScrollPhase::kMomentumEnded});
  }
}

void TouchscreenGestures::lifted(uint64_t arrived, std::vector<TouchPointer> &output) {
  switch (mode_) {
  case Mode::kIdle:
    break;

  case Mode::kPending: {
    if (caught_) {
      break;
    }
    // A tap: a click where the finger landed.
    auto click = at(landX_, landY_);
    click.button = kLeft;
    click.action = kPress;
    output.push_back(click);
    click.moves = false;
    click.action = kRelease;
    output.push_back(click);
    tapped_ = arrived;
    tapX_ = landX_;
    tapY_ = landY_;
    break;
  }

  case Mode::kPressed:
    output.push_back({.button = kLeft, .action = kRelease});
    tapped_ = 0;
    break;

  case Mode::kOne:
  case Mode::kTwo:
    if (scrolling_) {
      momentum_.release();
      endScroll(momentum_.coasting(), output);
    }
    [[fallthrough]];

  case Mode::kInert:
    tapped_ = 0;
    if (tapping_ && (arrived >= landed_) && (arrived - landed_ <= kTwoFingerTap)) {
      // A right click where the first finger landed.
      auto click = at(landX_, landY_);
      click.button = kRight;
      click.action = kPress;
      output.push_back(click);
      click.moves = false;
      click.action = kRelease;
      output.push_back(click);
    }
    break;
  }
  tapping_ = false;
  caught_ = false;
  mode_ = Mode::kIdle;
}

uint64_t TouchscreenGestures::deadline() const {
  return (mode_ == Mode::kPending) && !caught_ ? landed_ + kHold : 0;
}

std::vector<TouchPointer> TouchscreenGestures::wait(uint64_t now) {
  std::vector<TouchPointer> output;
  if ((mode_ == Mode::kPending) && !caught_ && (now >= landed_ + kHold)) {
    press(output);
  }
  return output;
}

std::vector<TouchPointer> TouchscreenGestures::coast(uint64_t now) {
  std::vector<TouchPointer> output;
  if (!momentum_.coasting()) {
    return output;
  }

  auto [dx, dy] = momentum_.step(now);
  scroll(dx, dy, ScrollPhase::kMomentum, output);
  if (!momentum_.coasting()) {
    output.push_back({.scrollPhase = ScrollPhase::kMomentumEnded});
  }
  return output;
}

std::vector<TouchPointer> TouchscreenGestures::cancel() {
  std::vector<TouchPointer> output;
  if (mode_ == Mode::kPressed) {
    output.push_back({.button = kLeft, .action = kRelease});
  }
  if (scrolling_) {
    endScroll(false, output);
  }
  if (momentum_.coasting()) {
    momentum_.stop();
    output.push_back({.scrollPhase = ScrollPhase::kMomentumEnded});
  }
  tapping_ = false;
  mode_ = fingers_.empty() ? Mode::kIdle : Mode::kInert;
  return output;
}
} // namespace desktop::compositor
