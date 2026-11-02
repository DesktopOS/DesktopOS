/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Frame records
 *   Desktop Crash Reporter
 **********************************************************/
#include "frames.h"

namespace desktop::crashreporter {

std::vector<uint64_t> walkFrames(uint64_t pc, uint64_t framePointer, uint64_t stackPointer,
                                 const WordReader &read, size_t limit) {
  std::vector<uint64_t> frames;
  if (!limit) {
    return frames;
  }
  frames.push_back(pc);

  auto floor = stackPointer;
  while (frames.size() < limit) {
    if ((framePointer < floor) || (framePointer - floor > kMaxFrameBytes) ||
        (framePointer % sizeof(uint64_t)) || (framePointer > UINT64_MAX - 2 * sizeof(uint64_t))) {
      break;
    }

    uint64_t caller = 0;
    uint64_t returnAddress = 0;
    if (!read(framePointer, caller) || !read(framePointer + sizeof(uint64_t), returnAddress) ||
        !returnAddress) {
      break;
    }
    frames.push_back(returnAddress);

    // The caller's record lies above this one, so the next must be strictly higher.
    floor = framePointer + 2 * sizeof(uint64_t);
    framePointer = caller;
  }

  return frames;
}
} // namespace desktop::crashreporter
