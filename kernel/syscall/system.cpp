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

  // Built here and copied out in one piece, so every number describes the same instant.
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

    // Relaxed loads with no lock, so the process ID and quantum start below are not read together;
    // an answer can pair a new process with an old start. See SystemProcessorInfo.
    staged[written] = {
        .number = block->number,
        .idleMicroseconds = block->idleMicroseconds.load(std::memory_order_relaxed),
        .runningProcessId = block->runningProcessId.load(std::memory_order_relaxed),
        .quantumStart = block->quantumStart.load(std::memory_order_relaxed),
    };
    ++written;
  }

  // Read the uptime once, and last. Once, because callers compute ratios against it and reading it
  // per processor would measure each against a different moment. Last, because it must be no
  // earlier than the counters above: read first, a processor starting a quantum or accumulating
  // idle time during the walk would report a value past the uptime, and a caller subtracting would
  // underflow.
  auto now = getMonotonicTicks();

  // Clamp as well, to make it a guarantee. The ordering above suffices where processors share one
  // counter (aarch64), but on x86_64 each processor reads its own TSC, and two need not agree to
  // the microsecond. A start later than the uptime is reported as the uptime, so the difference is
  // zero rather than huge.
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

  // Staged on the kernel stack, which bounds the count. The region table needs no lock (it is
  // written once during boot), but copying out entry by entry through a user pointer would be
  // wasteful.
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

  // The terminator is written separately because truncation is measured against the caller's
  // buffer: a short buffer gets a shorter, still terminated string, and `length` tells the caller
  // it was truncated.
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

  // Validated before creating the handle, since the handle would leak if it could not be reported.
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

  // Refused rather than clamped: a shortage larger than the machine is a caller bug, and clamping
  // would hide it.
  if (pages > totalPageCount()) {
    return SystemCallError::kOutOfBounds;
  }

  auto was = setSimulatedShortage(pages);
  space.copyIn(previous, &was, sizeof(was));
  return SystemCallError::kSuccess;
#else
  // Production kernels never simulate memory pressure. The call exists in both builds so the
  // numbers of later calls do not shift; only the result differs.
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

  // Both only return if the machine has no such path. Nothing was stopped and the caller is still
  // running, which kNoCall reports.
  return SystemCallError::kNoCall;
}
} // namespace desktop::kernel::syscall
