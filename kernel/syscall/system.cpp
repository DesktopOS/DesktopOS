/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System information system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

#include "../memory/memory_int.h"

#include <algorithm>

#include <kernel/commandline.h>
#include <kernel/compress.h>
#include <kernel/power.h>
#include <kernel/pressure.h>
#include <kernel/processor.h>
#include <kernel/system.h>

// The kernel side of common-include/base/system/system.h.
namespace desktop::kernel::syscall {

SystemCallError systemMemoryInfo(desktop::SystemMemoryInfo *info) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, info)) {
    return SystemCallError::kAccess;
  }

  // Built here and copied out in one piece, so that the numbers a caller reads were all true at the
  // same instant. Read one at a time through the pointer they would not be.
  desktop::SystemMemoryInfo answer = {
      .totalPages = totalPageCount(),
      .freePages = freePageCount(),
      .pageSize = kPageSize,
      .kernelPages = kernelPageCount(),
      .cachedPages = cachedPageCount(),
      .compressedPages = compressedPageCount(),
      .storePages = compressedStorePages(),
      .decompressions = decompressionCount(),
      .pressure = memoryPressure(),
      .faultReclaims = faultReclaimCount(),
  };

  space.copyIn(info, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError systemProcessorInfo(desktop::SystemProcessorInfo *entries, size_t count,
                                    uint64_t *upMicroseconds, size_t *reported) {
  if (!count || (count > desktop::kMaxProcessorInfoCount)) {
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, upMicroseconds) || !isWritable(space, reported) ||
      !isWritable(space, entries, count * sizeof(*entries))) {
    return SystemCallError::kAccess;
  }

  desktop::SystemProcessorInfo staged[desktop::kMaxProcessorInfoCount];
  size_t written = 0;
  for (unsigned number = 0; (number < processorCount()) && (written < count); ++number) {
    auto *block = pcb(number);
    if (!block) {
      continue;
    }

    // Every field is a relaxed load and no lock is taken. What that costs is that the identity and
    // the quantum start below are not read together, so an answer can pair a new process with an
    // old start; see the note on SystemProcessorInfo.
    staged[written] = {
        .number = block->number,
        .idleMicroseconds = block->idleMicroseconds.load(std::memory_order_relaxed),
        .runningProcessId = block->runningProcessId.load(std::memory_order_relaxed),
        .quantumStart = block->quantumStart.load(std::memory_order_relaxed),
    };
    ++written;
  }

  // The uptime last, and once. Once because every ratio a caller works out is taken against it, and
  // reading it per processor would measure each against a different moment. Last because the
  // counters above are what it has to be no earlier than: read first, every processor that starts a
  // quantum or accumulates idle time during the walk reports a figure past an uptime that was taken
  // before it happened, and a caller subtracting one from the other underflows.
  auto now = getMonotonicTicks();

  // And clamped, which is what makes it a guarantee rather than a near-certainty. The ordering
  // above settles it on a machine whose processors read one counter, which is what aarch64 has; on
  // x86_64 the clock is each processor's own timestamp counter, and two of them need not agree to
  // the microsecond. A start reported later than the uptime is reported as the uptime instead, so
  // the difference is zero rather than enormous.
  for (size_t index = 0; index < written; ++index) {
    staged[index].quantumStart = std::min(staged[index].quantumStart, now);
    staged[index].idleMicroseconds = std::min(staged[index].idleMicroseconds, now);
  }

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(upMicroseconds, &now, sizeof(now));
  space.copyIn(reported, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError systemRegionInfo(desktop::SystemRegionInfo *entries, size_t count,
                                 size_t *reported) {
  if (!count || (count > desktop::kMaxRegionInfoCount)) {
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, reported) || !isWritable(space, entries, count * sizeof(*entries))) {
    return SystemCallError::kAccess;
  }

  // Staged on the kernel stack, which is what bounds the count: the region table is read without a
  // lock -- it is written once during boot and never again -- but the copy out is still not
  // something to do a page at a time through a user pointer.
  desktop::SystemRegionInfo staged[desktop::kMaxRegionInfoCount];
  auto written = regionInfo(staged, count);

  space.copyIn(entries, staged, written * sizeof(*staged));
  space.copyIn(reported, &written, sizeof(written));
  return SystemCallError::kSuccess;
}

SystemCallError systemPoolInfo(desktop::SystemPoolInfo *info) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, info)) {
    return SystemCallError::kAccess;
  }

  desktop::SystemPoolInfo answer;
  poolInfo(answer);

  space.copyIn(info, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError systemCommandLine(char *buffer, size_t capacity, size_t *length) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, length) || (capacity && !isWritable(space, buffer, capacity))) {
    return SystemCallError::kAccess;
  }

  auto line = commandLine();
  size_t size = strlen(line);

  // The terminator is written separately rather than as part of the line, because what fits is
  // measured against the buffer and not against the line: a caller who asked for less than there is
  // gets a shorter string rather than an unterminated one, and learns from `length` that it is.
  if (capacity) {
    size_t written = (size < (capacity - 1)) ? size : (capacity - 1);
    char terminator = '\0';
    space.copyIn(buffer, line, written);
    space.copyIn(buffer + written, &terminator, sizeof(terminator));
  }

  space.copyIn(length, &size, sizeof(size));
  return SystemCallError::kSuccess;
}

SystemCallError systemPressureObject(desktop::PressureHandle *pressure) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Proved writable before the handle is made, because the handle is the only name for what it
  // names and one that could not be reported would be one nothing could ever close.
  if (!isWritable(space, pressure)) {
    return SystemCallError::kAccess;
  }

  auto handle = caller.handles().add(Pressure::instance(), PressureRights::kAll);
  space.copyIn(pressure, &handle, sizeof(handle));
  return SystemCallError::kSuccess;
}

SystemCallError systemSimulateShortage(uint64_t pages, uint64_t *previous) {
#ifdef DBG
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, previous)) {
    return SystemCallError::kAccess;
  }

  // Refused rather than clamped. A shortage larger than the machine is a caller that has worked one
  // out wrongly, and answering it with the largest sensible number would hide that.
  if (pages > totalPageCount()) {
    return SystemCallError::kOutOfBounds;
  }

  auto was = setSimulatedShortage(pages);
  space.copyIn(previous, &was, sizeof(was));
  return SystemCallError::kSuccess;
#else
  // A production kernel has no business pretending anything about its memory. The call is declared
  // in both builds so that the numbers of the calls after it do not move; only the answer differs.
  (void)pages;
  (void)previous;
  return SystemCallError::kNoCall;
#endif
}

SystemCallError systemPower(SystemHandle system, desktop::SystemPowerAction action) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kPowerOff)) {
    return SystemCallError::kAccess;
  }

  switch (action) {
  case desktop::SystemPowerAction::kOff:
    machinePowerOff();
    break;
  case desktop::SystemPowerAction::kReset:
    machineReset();
    break;
  default:
    return SystemCallError::kInvalid;
  }

  // Both return only when this machine has no such path. Nothing has been stopped and the caller is
  // still running, which is what kNoCall says.
  return SystemCallError::kNoCall;
}
} // namespace desktop::kernel::syscall
