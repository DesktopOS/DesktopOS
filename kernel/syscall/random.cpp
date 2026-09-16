/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Random number system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/random.h>
#include <kernel/system.h>

// The kernel side of common-include/base/system/random.h.
namespace desktop::kernel::syscall {
namespace {

// Bytes handled per pass. The buffer is on the kernel stack, as debugWrite's is.
constexpr size_t kChunk = 256;
} // namespace

SystemCallError randomRead(void *buffer, size_t length, int64_t timeout) {
  if (timeout < -1) {
    return SystemCallError::kInvalid;
  }

  if (!isUserRange(buffer, length)) {
    return SystemCallError::kAccess;
  }

  if (!kernel::randomWaitSeeded(timeout)) {
    if (!timeout) {
      return SystemCallError::kNotReady;
    }

    return (timeout > 0) ? SystemCallError::kTimedOut : SystemCallError::kInterrupted;
  }

  auto &space = currentProcess()->addressSpace();
  uint8_t local[kChunk];

  for (size_t done = 0; done < length;) {
    auto chunk = std::min(length - done, sizeof(local));
    kernel::randomRead(local, chunk);

    auto *target = addPtr(buffer, done);
    if (!isWritable(space, target, chunk)) {
      kernel::randomRead(local, sizeof(local));
      return SystemCallError::kAccess;
    }

    space.copyIn(target, local, chunk);

    done += chunk;
  }

  // Overwritten rather than zeroed: a store of zeroes to a dead local may be dropped, and this one
  // is another request's worth of output that nobody receives.
  kernel::randomRead(local, sizeof(local));
  return SystemCallError::kSuccess;
}

SystemCallError randomAdd(SystemHandle system, const void *buffer, size_t length) {
  auto &caller = *currentProcess();

  SystemRights rights;
  if (!caller.handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kSeedRandom)) {
    return SystemCallError::kAccess;
  }

  auto &space = caller.addressSpace();
  uint8_t local[kChunk];

  for (size_t done = 0; done < length;) {
    auto chunk = std::min(length - done, sizeof(local));
    auto *source = addPtr(buffer, done);
    if (!isReadable(space, source, chunk) || !space.copyOut(local, source, chunk)) {
      return SystemCallError::kAccess;
    }

    kernel::randomAdd(local, chunk, 8 * chunk);
    done += chunk;
  }

  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
