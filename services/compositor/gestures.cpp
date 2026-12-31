/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Touchpad gestures
 *   Desktop Compositor
 **********************************************************/
#include "gestures.h"

#include <algorithm>
#include <cmath>

namespace desktop::compositor {
namespace {
// pointer.capnp's Button and ButtonAction.
constexpr uint16_t kLeft = 1;
constexpr uint16_t kRight = 2;
constexpr uint16_t kMiddle = 3;
constexpr uint8_t kRelease = 0;
constexpr uint8_t kPress = 1;

// For a surface that gives no physical size. The Precision Touchpad specification requires one, so
// this is a guess at a typical resolution rather than a measured value.
constexpr double kFallbackMillimetersPerUnit = 0.025;

// Finger travel per wheel detent while scrolling with two fingers.
constexpr double kDetentMillimeters = 3.0;

// A thumb resting along the bottom edge of a clickpad, ready to press it, is not a finger: counting
// it would turn pointing into scrolling and every click into a right click. A contact landing this
// close to the bottom is taken for one until it travels far enough to be a finger after all.
constexpr double kThumbZone = 8.0;
constexpr double kThumbTravel = 2.0;

// A tap: every finger down and up within this time, moving no more than this far, each scaled by
// the tap sensitivity setting.
constexpr double kTapTime = 180 * 1000;
constexpr double kTapTravel = 1.5;

// With the button held, two fingers scroll together if one has gone no more than this many times as
// far as the other when the first has gone far enough to tell.
constexpr double kTogether = 3.0;

// Every finger must travel this far horizontally, at least twice its vertical travel, with the
// same three contacts down, before a swipe begins; or as far as a tap may, if that is farther. The
// distance is physical, independent of pointer speed and scale.
constexpr double kSwipeTravel = 3.0;

// Coasting after a two-finger flick: the speed it needs, the window it is measured over, how
// quickly it decays, and the speed at which it stops.
constexpr double kFlickSpeed = 40.0;
constexpr uint64_t kFlickWindow = 80 * 1000;
constexpr double kCoastTimeConstant = 0.35;
constexpr double kCoastStopSpeed = 4.0;
} // namespace

Gestures::Gestures(const TouchSurface &surface, const GestureSettings &settings)
    : surface_(surface), settings_(settings), pointer_(touchpadProfile()) {
  millimetersPerUnitX_ = (surface.width && surface.widthMicrometers)
                             ? surface.widthMicrometers / 1000.0 / surface.width
                             : kFallbackMillimetersPerUnit;
  millimetersPerUnitY_ = (surface.height && surface.heightMicrometers)
                             ? surface.heightMicrometers / 1000.0 / surface.height
                             : kFallbackMillimetersPerUnit;
}

double Gestures::millimetersX(int32_t x) const { return x * millimetersPerUnitX_; }
double Gestures::millimetersY(int32_t y) const { return y * millimetersPerUnitY_; }
double Gestures::tapTravel() const { return kTapTravel * settings_.tapSensitivity; }

uint16_t Gestures::buttonFor(unsigned fingers) const {
  // On a clickpad the surface is the only button, so the number of fingers on it says which button
  // a press means. A pad with buttons of its own has only the left one here.
  if (!surface_.clickpad || fingers <= 1) {
    return kLeft;
  }
  return fingers == 2 ? kRight : kMiddle;
}

GestureOutput Gestures::frame(const TouchFrame &frame) {
  GestureOutput output;

  // Each finger's movement since the last frame, for fingers in both.
  std::vector<Moved> moved;

  // Whether a contact landed or lifted.
  bool changed = false;

  std::vector<uint32_t> present;
  for (const auto &contact : frame.contacts) {
    auto x = millimetersX(contact.x);
    auto y = millimetersY(contact.y);
    auto found = std::find_if(tracked_.begin(), tracked_.end(), [&](const Tracked &tracked) {
      return tracked.identifier == contact.identifier;
    });

    if (!contact.touching) {
      if (found != tracked_.end()) {
        tracked_.erase(found);
        changed = true;
      }
      continue;
    }

    present.push_back(contact.identifier);
    if (found == tracked_.end()) {
      auto height = millimetersY(static_cast<int32_t>(surface_.height));
      auto thumb = surface_.clickpad && surface_.height && (y > height - kThumbZone);
      tracked_.push_back({contact.identifier, x, y, x, y, !contact.finger, thumb});
      changed = true;
      continue;
    }

    auto wasFinger = !found->palm && !found->thumb;
    // A contact judged a palm once is ignored until it lifts, since the judgement can flicker.
    found->palm = found->palm || !contact.finger;
    if (found->thumb && (std::hypot(x - found->startX, y - found->startY) > kThumbTravel)) {
      found->thumb = false;
    }
    if (!found->palm && !found->thumb) {
      moved.push_back({contact.identifier, x - found->x, y - found->y, wasFinger});
    }
    found->x = x;
    found->y = y;
  }

  // A contact the device stopped reporting without a lift has gone too.
  changed |=
      std::erase_if(tracked_, [&](const Tracked &tracked) {
        return std::find(present.begin(), present.end(), tracked.identifier) == present.end();
      }) != 0;

  unsigned fingers = 0;
  for (const auto &tracked : tracked_) {
    if (!tracked.palm && !tracked.thumb) {
      ++fingers;
      farthest_ =
          std::max(farthest_, std::hypot(tracked.x - tracked.startX, tracked.y - tracked.startY));
    }
  }

  if (fingers) {
    // A finger landing stops coasting, which ends the gesture it belonged to.
    if (momentum_.coasting()) {
      momentum_.stop();
      output.scrollEnds.push_back(ScrollPhase::kMomentumEnded);
    }
    if (!touching_) {
      touching_ = true;
      touchStart_ = frame.time;
      mostFingers_ = 0;
      farthest_ = 0;
      clicked_ = false;
      scrolled_ = false;
      pendingScrollX_ = 0;
      pendingScrollY_ = 0;
      swiping_ = false;
      swiped_ = false;
      following_ = false;
      momentum_.clear();
      scrollRemainderX_ = 0;
      scrollRemainderY_ = 0;
    }
    mostFingers_ = std::max(mostFingers_, fingers);
  }

  if (fingers == 3 && !buttonDown_ && !frame.button && !clicked_) {
    if (!swiping_) {
      swiping_ = true;
      momentum_.clear();
    }
    if (following_) {
      // One finger replaced by another within a frame moves nothing, since only those in both
      // frames count.
      double dx = 0;
      size_t counted = 0;
      for (const auto &one : moved) {
        if (one.continued) {
          dx += one.dx;
          ++counted;
        }
      }
      if (counted) {
        dx /= static_cast<double>(counted);
        swipeTravel_ += dx;
        swipeSpeed_.moved(frame.time, dx, 0);
        output.swipe = SwipePhase::kChanged;
        output.swipeTravel = -swipeTravel_;
      }
    } else if (lastFingers_ != 3 || moved.size() != 3 ||
               !std::all_of(moved.begin(), moved.end(),
                            [](const Moved &one) { return one.continued; })) {
      // Landing, lifting or replacing a contact starts a fresh measurement, so a change in the
      // contacts' center cannot masquerade as a swipe.
      for (auto &tracked : tracked_) {
        tracked.setStartX = tracked.x;
        tracked.setStartY = tracked.y;
      }
    } else if (!swiped_) {
      auto needed = std::max(kSwipeTravel, tapTravel());
      bool left = true;
      bool right = true;
      for (const auto &tracked : tracked_) {
        if (tracked.palm || tracked.thumb) {
          continue;
        }
        auto dx = tracked.x - tracked.setStartX;
        auto dy = tracked.y - tracked.setStartY;
        auto horizontal = std::abs(dx) >= 2 * std::abs(dy);
        left = left && horizontal && dx <= -needed;
        right = right && horizontal && dx >= needed;
      }
      if (left || right) {
        // Followed from here rather than from where they landed, so nothing jumps.
        swiped_ = following_ = true;
        swipeTravel_ = 0;
        swipeSpeed_.clear();
        output.swipe = SwipePhase::kBegan;
      }
    }
  } else if (following_) {
    following_ = false;
    output.swipe = frame.button ? SwipePhase::kCancelled : SwipePhase::kEnded;
    output.swipeTravel = -swipeTravel_;
    output.swipeSpeed = -swipeSpeed_.now().first;
  }

  // Motion is read only between frames with the same fingers down, since a finger landing or
  // lifting moves the contacts' center without anything having moved.
  if (buttonDown_) {
    if (changed) {
      startHeld();
    } else if (!moved.empty()) {
      moveHeld(moved, frame.time, output);
    }
  } else if (!swiping_ && fingers && (fingers == lastFingers_) && !moved.empty()) {
    if (fingers == 1) {
      // After scrolling, the finger left behind as the other lifts does not move the pointer.
      if (!scrolled_) {
        move(moved.front().dx, moved.front().dy, frame.time, output);
      }
    } else if (fingers == 2) {
      double dx = 0;
      double dy = 0;
      for (const auto &one : moved) {
        dx += one.dx;
        dy += one.dy;
      }
      dx /= static_cast<double>(moved.size());
      dy /= static_cast<double>(moved.size());
      if (!scrolled_) {
        // Fingers resting for a two-finger tap are never quite still, and a scroll would end the
        // tap, so scrolling waits until they have moved farther than a tap may.
        pendingScrollX_ += dx;
        pendingScrollY_ += dy;
        if (std::hypot(pendingScrollX_, pendingScrollY_) > tapTravel()) {
          scrolled_ = true;
          dx = pendingScrollX_;
          dy = pendingScrollY_;
        }
      }
      if (scrolled_) {
        momentum_.moved(frame.time, dx, dy);
        scroll(dx, dy, output);
      }
    }
  }

  if (output.scrollVertical || output.scrollHorizontal) {
    output.scrollPhase = scrolling_ ? ScrollPhase::kChanged : ScrollPhase::kBegan;
    scrolling_ = true;
  }

  // Two fingers becoming fewer ends a scroll; one moving fast enough keeps going.
  if (!swiping_ && (lastFingers_ == 2) && (fingers < 2) && scrolling_ && !buttonDown_) {
    momentum_.release();
  }

  bool buttonChanged = false;
  if (frame.button != buttonDown_) {
    if (frame.button) {
      pressed_ = buttonFor(fingers);
      output.buttons.emplace_back(pressed_, kPress);
      clicked_ = true;
    } else {
      output.buttons.emplace_back(pressed_, kRelease);
    }
    buttonDown_ = frame.button;
    buttonChanged = true;
    startHeld();
    for (auto &tracked : tracked_) {
      tracked.scrolls = false;
    }
    pendingScrollX_ = 0;
    pendingScrollY_ = 0;
  }

  // The scroll stops with its two fingers: as one lifts, another lands or the button is pressed or
  // released.
  bool scrollHeld = buttonDown_ ? held_ == Held::kScroll : fingers == 2 && !swiping_;
  if (scrolling_ && (buttonChanged || !scrollHeld)) {
    endScroll(momentum_.coasting(), output);
  }

  if (!fingers && touching_) {
    endTouch(frame.time, output);
  }

  lastFingers_ = fingers;
  return output;
}

void Gestures::endTouch(uint64_t time, GestureOutput &output) {
  touching_ = false;
  if (!settings_.tapToClick || clicked_ || scrolled_ || swiped_ || buttonDown_ || !mostFingers_ ||
      (static_cast<double>(time - touchStart_) > kTapTime * settings_.tapSensitivity) ||
      (farthest_ > tapTravel())) {
    return;
  }

  auto button = buttonFor(mostFingers_);
  output.buttons.emplace_back(button, kPress);
  output.buttons.emplace_back(button, kRelease);
}

void Gestures::move(double dx, double dy, uint64_t time, GestureOutput &output) {
  auto [x, y] = pointer_.move(
      dx, dy, time,
      {.speed = settings_.speed, .acceleration = settings_.acceleration, .scale = settings_.scale});
  output.dx += x;
  output.dy += y;
}

void Gestures::startHeld() {
  held_ = Held::kUndecided;
  for (auto &tracked : tracked_) {
    tracked.setStartX = tracked.x;
    tracked.setStartY = tracked.y;
  }
}

void Gestures::moveHeld(const std::vector<Moved> &moved, uint64_t time, GestureOutput &output) {
  if (held_ == Held::kUndecided) {
    // On a clickpad something on the surface is holding the button, be it a finger, a thumb or a
    // contact taken for a palm, so two fingers can only scroll with a third contact down.
    size_t needed = surface_.clickpad ? 3 : 2;
    bool scrolledBefore = false;
    std::vector<Tracked *> fingers;
    for (auto &tracked : tracked_) {
      if (!tracked.palm && !tracked.thumb) {
        fingers.push_back(&tracked);
        scrolledBefore = scrolledBefore || tracked.scrolls;
      }
    }

    if ((fingers.size() >= 2 && tracked_.size() >= needed) || scrolledBefore) {
      // Waiting to see which fingers move also keeps the pointer still as the fingers of a scroll
      // lift one after the other.
      auto travel = [](const Tracked *tracked) {
        return std::hypot(tracked->x - tracked->setStartX, tracked->y - tracked->setStartY);
      };
      std::sort(fingers.begin(), fingers.end(),
                [&](const Tracked *a, const Tracked *b) { return travel(a) > travel(b); });
      if (fingers.empty() || travel(fingers[0]) <= tapTravel()) {
        return;
      }

      auto &first = *fingers[0];
      auto firstX = first.x - first.setStartX;
      auto firstY = first.y - first.setStartY;
      for (auto &tracked : tracked_) {
        tracked.scrolls = false;
      }
      if (fingers.size() >= 2 && tracked_.size() >= needed) {
        auto &second = *fingers[1];
        auto secondX = second.x - second.setStartX;
        auto secondY = second.y - second.setStartY;
        bool together = travel(&second) * kTogether >= travel(&first) &&
                        firstX * secondX + firstY * secondY > 0;
        // A third finger moving with them is all of them dragging.
        bool others = fingers.size() > 2 && travel(fingers[2]) * 2 > travel(&second);
        if (together && !others) {
          held_ = Held::kScroll;
          first.scrolls = second.scrolls = true;
          scrollRemainderX_ = 0;
          scrollRemainderY_ = 0;
          scroll((firstX + secondX) / 2, (firstY + secondY) / 2, output);
          return;
        }
      }
      held_ = Held::kDrag;
      move(firstX, firstY, time, output);
      return;
    }
    held_ = Held::kDrag;
  }

  if (held_ == Held::kScroll) {
    double dx = 0;
    double dy = 0;
    for (const auto &one : moved) {
      auto found = std::find_if(tracked_.begin(), tracked_.end(), [&](const Tracked &tracked) {
        return tracked.identifier == one.identifier;
      });
      if (found != tracked_.end() && found->scrolls) {
        dx += one.dx / 2;
        dy += one.dy / 2;
      }
    }
    scroll(dx, dy, output);
    return;
  }

  // One finger presses a clickpad and another may move, so the finger that moved most is the one
  // dragging.
  auto most = *std::max_element(moved.begin(), moved.end(), [](const Moved &a, const Moved &b) {
    return std::hypot(a.dx, a.dy) < std::hypot(b.dx, b.dy);
  });
  move(most.dx, most.dy, time, output);
}

void Gestures::scroll(double dx, double dy, GestureOutput &output) {
  // Detents are positive away from the user and to the right, the way a wheel turns. Fingers moving
  // toward the user (dy positive) move content down with them, which shows what is above: scrolling
  // up, away. Without natural scrolling they turn the wheel instead, the other way.
  auto direction = (settings_.naturalScrolling ? 1.0 : -1.0) * kScrollDetent;
  scrollRemainderY_ += direction * dy / kDetentMillimeters;
  scrollRemainderX_ += -direction * dx / kDetentMillimeters;
  auto vertical = static_cast<int32_t>(scrollRemainderY_);
  auto horizontal = static_cast<int32_t>(scrollRemainderX_);
  scrollRemainderY_ -= vertical;
  scrollRemainderX_ -= horizontal;
  output.scrollVertical += vertical;
  output.scrollHorizontal += horizontal;
}

void Gestures::endScroll(bool coasts, GestureOutput &output) {
  scrolling_ = false;
  output.scrollEnds.push_back(ScrollPhase::kEnded);
  if (!coasts) {
    output.scrollEnds.push_back(ScrollPhase::kMomentumEnded);
  }
}

GestureOutput Gestures::coast(uint64_t now) {
  GestureOutput output;
  if (!momentum_.coasting()) {
    return output;
  }

  auto [dx, dy] = momentum_.step(now);
  scroll(dx, dy, output);
  if (output.scrollVertical || output.scrollHorizontal) {
    output.scrollPhase = ScrollPhase::kMomentum;
  }
  if (!momentum_.coasting()) {
    output.scrollEnds.push_back(ScrollPhase::kMomentumEnded);
  }
  return output;
}

void FingerSpeed::moved(uint64_t time, double dx, double dy) {
  samples_.push_back({time, dx, dy});
  std::erase_if(samples_, [&](const Sample &sample) { return time - sample.time > kFlickWindow; });
}

std::pair<double, double> FingerSpeed::now() const {
  if (samples_.size() < 2 || samples_.back().time <= samples_.front().time) {
    return {0, 0};
  }
  auto span = static_cast<double>(samples_.back().time - samples_.front().time) / 1e6;
  double dx = 0;
  double dy = 0;
  for (size_t i = 1; i < samples_.size(); ++i) {
    dx += samples_[i].dx;
    dy += samples_[i].dy;
  }
  return {dx / span, dy / span};
}

void Momentum::release() {
  auto [across, down] = recent_.now();
  if (std::hypot(across, down) >= kFlickSpeed) {
    coasting_ = true;
    last_ = 0;
    speedX_ = across;
    speedY_ = down;
  }
  recent_.clear();
}

std::pair<double, double> Momentum::step(uint64_t now) {
  if (!coasting_) {
    return {0, 0};
  }

  if (!last_ || (now <= last_)) {
    last_ = now;
    return {0, 0};
  }

  // Speed decays exponentially; the distance covered over the interval is its integral.
  auto interval = (now - last_) / 1e6;
  last_ = now;
  auto decay = std::exp(-interval / kCoastTimeConstant);
  auto travel = kCoastTimeConstant * (1 - decay);
  std::pair<double, double> covered = {speedX_ * travel, speedY_ * travel};
  speedX_ *= decay;
  speedY_ *= decay;

  if (std::hypot(speedX_, speedY_) < kCoastStopSpeed) {
    coasting_ = false;
  }
  return covered;
}
} // namespace desktop::compositor
