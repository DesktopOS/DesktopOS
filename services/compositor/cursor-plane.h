/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The cursor the display draws
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstdint>
#include <optional>

namespace desktop::compositor {

// What the display has been told about the cursor it draws, and what to tell it next. Arithmetic
// only, so it is tested on the build machine. The Screen does the calls, one at a time, so a burst
// of pointer reports sends the newest position once the last has been answered. See
// services/windows.md, Input.
//
// Until the first picture is answered the display has shown nothing and the Scene goes on drawing
// the cursor. A picture the display cannot take, such as one too large for a message, leaves the
// Scene drawing that one, and the next picture tries the display again. A failure means the display
// draws no cursor at all, so nothing more is sent.
class CursorPlane {
public:
  enum class Step { kNone, kImage, kMove };

  // Where the cursor goes, for a moveCursor call.
  struct Move {
    int32_t x = 0;
    int32_t y = 0;
    bool visible = false;
  };

  // Starts using the display's cursor, beginning by telling it the current picture.
  void start() {
    started_ = true;
    answered_ = false;
    fits_ = false;
    sentImage_ = wantedImage_ - 1;
    sent_.reset();
  }

  // Whether the display's cursor is in use at all.
  bool started() const { return started_; }

  // Stops, for good until the next start().
  void stop() { started_ = false; }

  // Whether the display is showing the cursor, so the Scene does not.
  bool on() const { return started_ && answered_ && fits_; }

  // The picture changed.
  void imageChanged() { ++wantedImage_; }

  // Where the cursor is and whether it is shown at all.
  void moved(int32_t x, int32_t y, bool visible) { wanted_ = {x, y, visible}; }

  // What to send next.
  Step next() const {
    if (!started_) {
      return Step::kNone;
    }
    if (sentImage_ != wantedImage_) {
      return Step::kImage;
    }
    return differs(effective()) ? Step::kMove : Step::kNone;
  }

  // A picture is on its way.
  void sendingImage() { sentImage_ = wantedImage_; }

  // That picture was answered: it will be shown, or, not `fits`, it cannot be, so the Scene draws
  // it.
  void answered(bool fits) {
    answered_ = true;
    fits_ = fits;
  }

  // A moveCursor is on its way, with this.
  Move sendingMove() {
    auto move = effective();
    sent_ = move;
    return move;
  }

private:
  Move effective() const {
    auto move = wanted_;
    move.visible = move.visible && on();
    return move;
  }

  bool differs(const Move &move) const {
    if (!sent_) {
      return move.visible;
    }
    return (sent_->visible != move.visible) ||
           (move.visible && ((sent_->x != move.x) || (sent_->y != move.y)));
  }

  bool started_ = false;
  bool answered_ = false;
  bool fits_ = false;
  uint64_t wantedImage_ = 1;
  uint64_t sentImage_ = 0;
  Move wanted_;
  std::optional<Move> sent_;
};
} // namespace desktop::compositor
