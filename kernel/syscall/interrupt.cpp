/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Interrupt system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <desktop/device_table.h>
#include <kernel/interrupt.h>
#include <kernel/system.h>

// The kernel side of common-include/base/system/interrupt.h.
namespace desktop::kernel::syscall {

SystemCallError interruptCreate(SystemHandle system, uint32_t number, uint32_t flags,
                                InterruptHandle *interrupt) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kCreateInterrupt)) {
    return SystemCallError::kAccess;
  }

  // Nothing else is defined, and a flag nobody named is a caller describing a line some way this
  // does not implement rather than a bit to ignore.
  if (flags & ~(kInterruptLevel | kInterruptActiveLow)) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, interrupt)) {
    return SystemCallError::kAccess;
  }

  // A line this machine does not have, and one something else already holds, both throw and reach
  // user mode as an errno through the dispatcher.
  auto created = Interrupt::create(number, flags);
  auto value = InterruptHandle(caller.handles().add(created, InterruptRights::kAll));

  space.copyIn(interrupt, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError interruptCreateMessage(SystemHandle system, uint32_t requester,
                                       InterruptHandle *interrupt, uint64_t *address,
                                       uint32_t *data) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kCreateInterrupt)) {
    return SystemCallError::kAccess;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, interrupt) || !isWritable(space, address) || !isWritable(space, data)) {
    return SystemCallError::kAccess;
  }

  uint64_t target = 0;
  uint32_t message = 0;

  // A machine with no message interrupts, and one that has run out of them, both throw and reach
  // user mode as an errno through the dispatcher.
  auto created = Interrupt::createMessage(requester, target, message);
  auto value = InterruptHandle(caller.handles().add(created, InterruptRights::kAll));

  space.copyIn(interrupt, &value, sizeof(value));
  space.copyIn(address, &target, sizeof(target));
  space.copyIn(data, &message, sizeof(message));
  return SystemCallError::kSuccess;
}

SystemCallError interruptAck(InterruptHandle interrupt) {
  auto slot = slotOf(interrupt);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();

  InterruptRights rights;
  auto object = caller.handles().lookup<Interrupt>(slot, rights);
  if (!object) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, InterruptRights::kAck)) {
    return SystemCallError::kAccess;
  }

  object->acknowledge();
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
