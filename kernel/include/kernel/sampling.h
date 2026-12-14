/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sampling profiler
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// The trace's sample category: a timer on each busy processor records what it interrupted, with a
// frame-pointer walk of the stack. Spans say which operation was slow; samples say which code
// inside it. See library/trace.md#sampling.
namespace desktop::kernel {
struct TrapFrame;

// Where the code a trap frame interrupted was: its program counter, frame pointer and stack
// pointer, and whether it was a program rather than the kernel. The architecture's half, in
// arch/<arch>/context.cpp.
struct FrameLocation {
  uintptr_t pc;
  uintptr_t framePointer;
  uintptr_t stackPointer;
  bool user;
};

FrameLocation locateFrame(const TrapFrame &frame);

// The frame a thread that is not running left on its kernel stack as it was switched out, or that
// its creation laid down for its first switch, found from the stack pointer the switch saved.
const TrapFrame &switchedFrame(const uintptr_t *stackPointer);

// Follows the chain of frame records on a kernel stack from `framePointer`, appending each return
// address to `into`, and returns how many it appended. The walk reads only [low, high), which the
// caller has checked is committed stack, and stops where the chain leaves it. panic uses it too.
// With `repeats`, a return address the same as the last appended adds to its count there instead,
// so a recursion takes one entry however deep it went.
size_t walkKernelFrames(uintptr_t framePointer, uintptr_t low, uintptr_t high, uint64_t *into,
                        size_t room, uint32_t *repeats = nullptr);

// Called when the category is turned on, at passive level. Arms the sampling timer of every
// processor running a thread, since one that never idles would otherwise not be sampled until it
// did, and records the objects every process has placed, so samples taken in them can be named.
void startSampling();

// Called on the processor that is switching, at every switch, before the current thread changes:
// `wasIdle` and `toIdle` say whether it is leaving and going to its idle thread. An idle processor
// is not sampled, and its timer is not kept armed for it; the part of the period it had left is
// kept for when it is next busy. A sample that came due while the outgoing thread ran, and whose
// interrupt has not arrived, is taken here for that thread.
void samplingSwitch(bool wasIdle, bool toIdle, uint64_t now);

// Called by the timer interrupt, at timer level, with the state it interrupted. Takes a sample if
// one is due and returns when the next one is, or kNoDeadline if this processor is not sampling.
uint64_t samplingTimer(const TrapFrame &frame, uint64_t now);
} // namespace desktop::kernel
