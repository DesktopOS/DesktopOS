/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Event system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <base/system/event.h>
#include <kernel/event.h>

// The kernel side of common-include/base/system/event.h.
namespace desktop::kernel::syscall {
namespace {

// The end named by `event` if the handle carries `required`, or the error to return.
SystemCallError lookupEnd(EventHandle event, EventRights required, EventRef &end) {
  auto slot = slotOf(event);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  EventRights rights;
  end = currentProcess()->handles().lookup<Event>(slot, rights);
  if (!end) {
    return SystemCallError::kBadFile;
  }

  return hasRights(rights, required) ? SystemCallError::kSuccess : SystemCallError::kAccess;
}

// Programs change only the bits whose meaning they agree on; the kernel owns kEventPeerClosed.
bool userBitsOnly(uint32_t clear, uint32_t set) { return !((clear | set) & ~kEventUserSignals); }
} // namespace

SystemCallError eventCreate(EventHandle *end0, EventHandle *end1) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Validate both out parameters before creating anything, as channelCreate does: an end whose
  // handle could not be reported would leak.
  if (!isWritable(space, end0) || !isWritable(space, end1)) {
    return SystemCallError::kAccess;
  }

  EventRef first;
  EventRef second;
  Event::create(first, second);

  auto value0 = caller.handles().add(first, EventRights::kAll);

  // Both handles or neither, as in channelCreate.
  handle value1;
  try {
    value1 = caller.handles().add(second, EventRights::kAll);
  } catch (...) {
    caller.handles().remove(value0);
    throw;
  }

  auto handle0 = EventHandle(value0);
  auto handle1 = EventHandle(value1);
  space.copyIn(end0, &handle0, sizeof(handle0));
  space.copyIn(end1, &handle1, sizeof(handle1));

  return SystemCallError::kSuccess;
}

SystemCallError eventSignal(EventHandle event, uint32_t clear, uint32_t set) {
  if (!userBitsOnly(clear, set)) {
    return SystemCallError::kInvalid;
  }

  EventRef end;
  if (auto error = lookupEnd(event, EventRights::kSignal, end);
      error != SystemCallError::kSuccess) {
    return error;
  }

  end->change(clear, set);
  return SystemCallError::kSuccess;
}

SystemCallError eventSignalPeer(EventHandle event, uint32_t clear, uint32_t set) {
  if (!userBitsOnly(clear, set)) {
    return SystemCallError::kInvalid;
  }

  EventRef end;
  if (auto error = lookupEnd(event, EventRights::kSignalPeer, end);
      error != SystemCallError::kSuccess) {
    return error;
  }

  return end->changePeer(clear, set) ? SystemCallError::kSuccess : SystemCallError::kNotFound;
}

SystemCallError eventRead(EventHandle event, uint32_t *bits) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, bits)) {
    return SystemCallError::kAccess;
  }

  EventRef end;
  if (auto error = lookupEnd(event, EventRights::kObserve, end);
      error != SystemCallError::kSuccess) {
    return error;
  }

  auto value = end->read();
  space.copyIn(bits, &value, sizeof(value));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
