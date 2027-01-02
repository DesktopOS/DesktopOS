/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Recording through a Mac's audio DMA controllers
 *   Desktop Drivers
 **********************************************************/
#include "recording.h"

#include <algorithm>
#include <utility>

namespace desktop::admac {
namespace {
constexpr uint64_t kSecond = 1'000'000;
}

void Recording::start(const uint8_t *bytes, uint64_t address, uint32_t frames, uint64_t now) {
  bytes_ = bytes;
  address_ = address;
  frames_ = frames;
  next_ = 0;
  first_ = true;
  progressed_ = now;
  channel_.prepare(frame_, word_);
  for (uint32_t piece = 0; piece < kPieces; ++piece) {
    (void)give(piece);
  }
  channel_.start();
}

bool Recording::give(uint32_t piece) {
  auto size = frames_ * frameBytes_;
  return channel_.give(address_ + uint64_t{piece} * size, size);
}

// The last piece's last frame has just arrived, and those before it so much earlier.
void Recording::arrived(uint32_t pieces, uint64_t now,
                        const std::function<void(const Piece &piece)> &take) {
  auto length = uint64_t{frames_} * kSecond / rate_;
  auto since = now - std::exchange(progressed_, now);

  // The channel stood still while it had no memory to fill, if what arrived took more than another
  // piece's time. That was after the pieces it had, which the first here may not be one of.
  uint64_t lost = 0;
  if (!std::exchange(first_, false) && (since > (pieces + 1) * length)) {
    lost = (since - pieces * length) * rate_ / kSecond;
  }
  for (auto left = pieces; left; --left) {
    auto piece = next_;
    next_ = (piece + 1) % kPieces;
    take({bytes_ + size_t{piece} * frames_ * frameBytes_, now - std::min(now, left * length),
          std::exchange(lost, 0)});
    (void)give(piece);
  }
}
} // namespace desktop::admac
