/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A program's places for pictures
 *   Desktop Camera Service
 **********************************************************/
#pragma once
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>

// Which of the places a program was given hold pictures, and which it is reading
// (services/cameras/cameras.capnp's start). A program that is late keeps the latest pictures and
// loses the ones between, and never the one it is reading. Tested on the build machine.
namespace desktop::cameras {

struct Picture {
  uint32_t place = 0;
  uint32_t length = 0;
  uint64_t time = 0;
  uint64_t sequence = 0;

  bool operator==(const Picture &) const = default;
};

// One being read and two waiting.
inline constexpr uint32_t kPlaces = 3;

class Pool {
public:
  Pool() {
    for (uint32_t place = 0; place < kPlaces; ++place) {
      free_.push_back(place);
    }
  }

  // Where the next picture goes: a free place, or the oldest waiting one's.
  uint32_t place() {
    if (free_.empty()) {
      free_.push_back(waiting_.front().place);
      waiting_.pop_front();
    }
    return free_.front();
  }

  // The place place() answered holds a picture.
  void filled(Picture picture) {
    free_.pop_front();
    waiting_.push_back(picture);
  }

  bool waiting() const { return !waiting_.empty(); }

  // Gives back the picture taken last.
  void giveBack() {
    if (taken_) {
      free_.push_back(*std::exchange(taken_, {}));
    }
  }

  // The oldest picture waiting, once waiting() says there is one.
  Picture take() {
    auto picture = waiting_.front();
    waiting_.pop_front();
    taken_ = picture.place;
    return picture;
  }

private:
  std::deque<uint32_t> free_;
  std::deque<Picture> waiting_;
  std::optional<uint32_t> taken_;
};
} // namespace desktop::cameras
