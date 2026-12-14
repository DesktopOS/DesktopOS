/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Debug port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/commandline.h>
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/lockup.h>
#include <kernel/pageset.h>
#include <kernel/system.h>
#include <memory>
#include <new>

// The kernel side of common-include/base/system/debug.h.
namespace desktop::kernel::syscall {

// What a write is staged in on the kernel stack, which is four pages, most needed by the exception
// unwinder. debugLogRead copies in chunks of this size.
constexpr size_t kMaxWriteLength = 256;

// The most a write puts on the port in one piece, under one hold of the port's lock, staged through
// the heap when it is longer than the stack's buffer. A line no longer than this is never cut by
// another processor's write: the trace transport writes lines of about a kilobyte from many
// processes at once, and depends on each arriving whole
// (library/trace.md#record-and-buffer-design). Bounded, since the port is held at high level and
// other processors wanting it spin there.
constexpr size_t kWholeWriteLength = 2048;

SystemCallError debugWrite(const void *buffer, size_t length, size_t *written) {
  if (!isUserRange(buffer, length)) {
    return SystemCallError::kFault;
  }

  auto &space = currentProcess()->addressSpace();

  if (!isWritable(space, written)) {
    return SystemCallError::kFault;
  }

  size_t count = 0;

  char small[kMaxWriteLength];
  char *local = small;
  size_t capacity = sizeof(small);
  std::unique_ptr<char[]> large;
  if (length > sizeof(small)) {
    large.reset(new (std::nothrow) char[kWholeWriteLength]);
    if (large) {
      local = large.get();
      capacity = kWholeWriteLength;
    }
  }

  while (count < length) {
    auto chunk = std::min(length - count, capacity);

    if (!space.copyOut(local, addPtr(buffer, count), chunk)) {
      // A short write if some of the buffer was written before the unmapped page, as a caller with
      // a partially valid buffer should see; an error only if nothing was.
      if (!count) {
        return SystemCallError::kFault;
      }

      break;
    }

    desktop::debugWrite(local, chunk);
    count += chunk;
  }

  space.copyIn(written, &count, sizeof(count));
  return SystemCallError::kSuccess;
}

SystemCallError debugConsoleRelease() {
  consoleRelease();
  return SystemCallError::kSuccess;
}

SystemCallError debugLogRead(SystemHandle system, uint64_t position, void *buffer, size_t *length,
                             uint64_t *start) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kReadLog)) {
    return SystemCallError::kAccessDenied;
  }

  auto &space = caller.addressSpace();
  size_t capacity = 0;
  if (!isWritable(space, start) || !isWritable(space, length) ||
      !space.copyOut(&capacity, length, sizeof(capacity)) || !isUserRange(buffer, capacity)) {
    return SystemCallError::kFault;
  }

  // In chunks through the kernel stack, as debugWrite does. Each chunk is copied under the port's
  // lock, but the ring can move between chunks, so copying stops at the first chunk that did not
  // continue where the previous one ended.
  uint64_t first = 0;
  size_t count = 0;
  while (count < capacity) {
    char local[kMaxWriteLength];
    uint64_t from = 0;
    auto chunk = debugLogCopy(count ? first + count : position, local,
                              std::min(capacity - count, sizeof(local)), from);
    if (!count) {
      first = from;
    } else if (from != first + count) {
      break;
    }

    if (!chunk) {
      break;
    }

    if (!isWritable(space, addPtr(buffer, count), chunk)) {
      return SystemCallError::kFault;
    }

    space.copyIn(addPtr(buffer, count), local, chunk);
    count += chunk;
  }

  // A zero capacity still reports where the next read would start.
  if (!capacity) {
    debugLogCopy(position, nullptr, 0, first);
  }

  space.copyIn(start, &first, sizeof(first));
  space.copyIn(length, &count, sizeof(count));
  return SystemCallError::kSuccess;
}
namespace {
// The processor that called debugHang, which takes over this one's part in the timer queue.
std::atomic_uint HangCaller;

// Run on the processor debugHang chose, at dispatch level, where a deferred call runs.
//
// Leaves the timer queue first. Whichever processor last looked at it promises the next look, and
// a hung one would keep that promise from every other: the watchdog thread's timer would never
// fire, and a hard lockup with every other processor idle would go unreported. That is a gap the
// watchdog has for any processor that hangs on its own (kernel/watchdog.md); the test is of the
// checks, not of it.
[[noreturn]] void hang(Irql level) {
  leaveTimerQueue(HangCaller.load());
  reportPrintf("Processor %u is hanging at protection level %llu, as a test asked.",
               currentPcb()->number, static_cast<unsigned long long>(level));
  InterruptProtection::raise(level);
  for (;;) {
    cpuRelax();
  }
}

// Recurses until the thread's kernel stack runs into its guard page. Each frame keeps a buffer it
// reads after the call, so the compiler can neither inline the recursion nor make it a loop, and
// the depth check it can never reach keeps it from calling the recursion infinite.
[[gnu::noinline]] uint64_t overflowStack(uint64_t depth) {
  volatile uint8_t frame[256];
  frame[0] = static_cast<uint8_t>(depth);
  if (depth == UINT64_MAX) {
    return frame[0];
  }
  return overflowStack(depth + 1) + frame[0];
}

void hangAtDispatch(void *) { hang(Irql::kDispatch); }
void hangMasked(void *) { hang(Irql::kHigh); }

Dpc HangAtDispatch(hangAtDispatch);
Dpc HangMasked(hangMasked);
} // namespace

SystemCallError debugHang(desktop::Hang kind) {
  // Any program could otherwise stop the machine.
  if (!commandLineNumber("debughang", 0)) {
    return SystemCallError::kAccessDenied;
  }

  Dpc *hanging = nullptr;
  switch (kind) {
  case desktop::Hang::kDispatch:
    hanging = &HangAtDispatch;
    break;
  case desktop::Hang::kInterrupts:
    hanging = &HangMasked;
    break;
  case desktop::Hang::kStack:
    reportPrintf("Thread %llu is overflowing its kernel stack, as a test asked.",
                 static_cast<unsigned long long>(currentThread()->getId()));
    overflowStack(0);
    return SystemCallError::kSuccess;
  case desktop::Hang::kWatch:
  case desktop::Hang::kUnwatch:
    watchUserSpace(kind == desktop::Hang::kWatch, currentProcess()->getId());
    return SystemCallError::kSuccess;
  default:
    return SystemCallError::kInvalid;
  }

  // The highest-numbered processor that is not the caller's; the caller's own only on a machine
  // with one processor. Raising the level rather than clearing the interrupt flag is the same to
  // the watchdogs on both architectures: at the highest level no interrupt is taken but an NMI.
  unsigned self;
  {
    InterruptProtection::Region region(Irql::kDispatch);
    self = currentPcb()->number;
  }

  auto target = self;
  for (auto number = NumProcessors; number-- > 0;) {
    if (number != self) {
      target = static_cast<unsigned>(number);
      break;
    }
  }

  HangCaller.store(self);
  hanging->queue(static_cast<int>(target));
  return SystemCallError::kSuccess;
}

SystemCallError debugPreviousLog(SystemHandle system, PagesetHandle *pageset, size_t *length) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kReadLog)) {
    return SystemCallError::kAccessDenied;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset) || !isWritable(space, length)) {
    return SystemCallError::kFault;
  }

  size_t count = 0;
  auto previous = desktop::debugPreviousLog(count);
  if (!previous) {
    return SystemCallError::kNotFound;
  }

  // Read-only, since every caller shares the one copy.
  constexpr auto kPreviousRights =
      PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead;
  auto value = PagesetHandle(caller.handles().add(previous, kPreviousRights));

  space.copyIn(pageset, &value, sizeof(value));
  space.copyIn(length, &count, sizeof(count));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
