/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Frame records
 *   Desktop Crash Reporter
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

// Walks a stopped thread's stack by its frame records. See services/crashreporter.md#unwinding.
namespace desktop::crashreporter {

// Reads one aligned word of the crashed process's memory, returning false where it cannot.
using WordReader = std::function<bool(uint64_t address, uint64_t &value)>;

// The furthest one frame record may lie above the one before it. Further is taken for a chain the
// walk has lost, such as a frame pointer some code used as an ordinary register, rather than a
// frame that large. The kernel's sampling walk uses the same bound.
inline constexpr uint64_t kMaxFrameBytes = 1024 * 1024;

// The program counter and then the return address of each frame record in the chain from
// `framePointer`, at most `limit` in all.
//
// Every function the tree compiles keeps a record, the caller's frame pointer and then the return
// address, with the frame pointer register pointing at it (library/trace.md#frame-records). The
// walk stops where the chain ends with a zero, or where it stops climbing: a record below
// `stackPointer`, below or beside the last, or implausibly far above it is not one.
std::vector<uint64_t> walkFrames(uint64_t pc, uint64_t framePointer, uint64_t stackPointer,
                                 const WordReader &read, size_t limit);
} // namespace desktop::crashreporter
