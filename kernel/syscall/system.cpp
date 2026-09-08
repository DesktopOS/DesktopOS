/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System information system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

#include "../memory/memory_int.h"

#include <kernel/commandline.h>
#include <kernel/compress.h>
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
      .compression = compressionEnabled() ? 1u : 0u,
      .pressure = memoryPressure(),
      .faultReclaims = faultReclaimCount(),
  };

  space.copyIn(info, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError systemCompressionControl(SystemHandle system, uint32_t wanted, uint32_t *previous) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kSetMemoryPolicy)) {
    return SystemCallError::kAccess;
  }

  // The out parameter is proved writable before anything changes, so that a caller which cannot be
  // told the old value is one that did not change it and has nothing to put back.
  auto &space = caller.addressSpace();
  if (previous && !isWritable(space, previous)) {
    return SystemCallError::kAccess;
  }

  uint32_t was = setCompressionEnabled(wanted != 0) ? 1 : 0;
  if (previous) {
    space.copyIn(previous, &was, sizeof(was));
  }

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

  // The uptime first, and once. Every ratio a caller works out is taken against it, so reading it
  // per processor would be measuring each one against a different moment -- and a processor whose
  // quantum began after the uptime was read would appear to have started in the future.
  auto now = getMonotonicTicks();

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
} // namespace desktop::kernel::syscall
