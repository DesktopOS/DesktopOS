/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: an audio DMA controller
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

namespace desktop::macmodel {
// A channel something is behind: an even one from memory, and an odd one to it.
struct AdmacUse {
  uint32_t number = 0;

  // The bytes of a sample of every channel, 48,000 of which pass in a second, and how many words
  // move together and the bytes of one, as the channel has to be told.
  uint32_t frameBytes = 0;
  uint32_t together = 0;
  uint32_t wordBytes = sizeof(uint32_t);

  // Whether what is behind it plays or records now, and what it records from frame `frame` on, or
  // what becomes of what it plays, if anything does.
  bool (*moves)() = nullptr;
  void (*make)(uint32_t *samples, uint32_t frames, uint64_t frame) = nullptr;
  void (*take)(const uint32_t *samples, uint32_t frames) = nullptr;
};

// One of the Mac's audio DMA controllers, which moves samples at the rate what is behind it plays
// or records them. Each device behind one takes its lock around every call.
class Admac {
public:
  using Use = AdmacUse;

  // Raises `line`, which is connected to its interrupt `output`. `reach` copies to or from memory
  // it reaches.
  constexpr Admac(uint32_t line, uint32_t output,
                  void (*reach)(uint64_t address, void *own, uint64_t size, bool write),
                  const Use &first, const Use &second = {}, const Use &third = {},
                  const Use &fourth = {})
      : line_(line), output_(output), reach_(reach),
        channels_{{.use = first}, {.use = second}, {.use = third}, {.use = fourth}} {}

  // Its registers.
  uint32_t read(uint64_t offset);
  void write(uint64_t offset, uint32_t value);

  // Moves what has been played or recorded by `now`, as `nanoseconds` has it. To be called whenever
  // something changed as well, and at the time it returns, or zero if nothing moves.
  uint64_t advance(uint64_t now);

  // Whether a channel was started.
  bool runs(uint32_t number) const;

  // Stops and forgets everything.
  void reset();

private:
  static constexpr uint32_t kMost = 4;
  struct Piece {
    uint64_t address;
    uint32_t bytes;
  };
  struct Channel {
    Use use = {};
    bool running = false;
    bool moving = false;
    uint32_t width = 0;
    uint32_t buffer = 0;
    uint32_t burst = 0;
    uint32_t status = 0;
    uint32_t interrupts = 0;

    // What it was given, with the words of an entry that is not whole yet, and how many pieces are
    // done with that it has not been asked about.
    Piece pieces[kMost] = {};
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t words[4] = {};
    uint32_t wordCount = 0;
    uint32_t reports = 0;
    uint32_t reportWords = 0;

    // When the first piece began, and how many frames have passed.
    uint64_t since = 0;
    uint64_t frames = 0;
  };

  Channel *channelAt(uint64_t number);
  void move(Channel &channel);
  void needOwnMemory(const Channel &channel) const;
  void updateLine() const;

  uint32_t line_;
  uint32_t output_;
  void (*reach_)(uint64_t, void *, uint64_t, bool);
  Channel channels_[4];
};
} // namespace desktop::macmodel
