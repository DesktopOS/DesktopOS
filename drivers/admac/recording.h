/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Recording through a Mac's audio DMA controllers
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "admac.h"

#include <cstdint>
#include <functional>

namespace desktop::admac {
// Samples on their way from a channel, which goes through pieces of memory of equal length in turn.
class Recording {
public:
  // As many pieces as the channel holds.
  static constexpr uint32_t kPieces = kMostQueued;

  // `frameBytes` is how large one sample of every channel is, and `rate` how many there are a
  // second.
  Recording(Channel &channel, Frame frame, uint32_t frameBytes, uint32_t rate,
            Word word = Word::k32)
      : channel_(channel), frame_(frame), word_(word), frameBytes_(frameBytes), rate_(rate) {}

  // Starts the channel, `frames` a piece, in memory for kPieces of them. Times are in microseconds.
  void start(const uint8_t *bytes, uint64_t address, uint32_t frames, uint64_t now);
  void stop() { channel_.stop(); }

  // A piece, when its first sample was taken, and how many frames before that never arrived.
  struct Piece {
    const uint8_t *bytes;
    uint64_t time;
    uint64_t lost;
  };

  // Hands over the next so many pieces, which have just arrived, and gives each back to the
  // channel.
  void arrived(uint32_t pieces, uint64_t now, const std::function<void(const Piece &piece)> &take);

  // When pieces last arrived.
  uint64_t progressed() const { return progressed_; }

private:
  bool give(uint32_t piece);

  Channel &channel_;
  Frame frame_;
  Word word_;
  uint32_t frameBytes_;
  uint32_t rate_;
  const uint8_t *bytes_ = nullptr;
  uint64_t address_ = 0;
  uint32_t frames_ = 0;
  uint32_t next_ = 0;
  uint64_t progressed_ = 0;
  bool first_ = true;
};
} // namespace desktop::admac
