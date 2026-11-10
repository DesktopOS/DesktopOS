/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <desktop/device_table.h>
#include <kernel/device.h>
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
    return SystemCallError::kAccessDenied;
  }

  // No other flags are defined; an unknown flag describes signalling this does not implement, so it
  // is refused rather than ignored.
  if (flags & ~(kInterruptLevel | kInterruptActiveLow)) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, interrupt)) {
    return SystemCallError::kFault;
  }

  // A line the machine does not have, or one already held, throws and reaches user mode as an errno
  // through the dispatcher.
  auto created = Interrupt::create(number, flags);
  auto value = InterruptHandle(caller.handles().add(created, InterruptRights::kAll));

  space.copyIn(interrupt, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError interruptCreateMessage(DeviceHandle device, uint32_t processor,
                                       InterruptHandle *interrupt, uint64_t *address,
                                       uint32_t *data) {
  auto &caller = *currentProcess();

  DeviceRights rights;
  auto owner = caller.handles().lookup<Device>(slotOf(device), rights);
  if (!owner) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, DeviceRights::kInterrupt)) {
    return SystemCallError::kAccessDenied;
  }

  if (processor == base::kAnyProcessor) {
    processor = currentPcb()->number;
  } else if (processor >= processorCount()) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, interrupt) || !isWritable(space, address) || !isWritable(space, data)) {
    return SystemCallError::kFault;
  }

  uint64_t target = 0;
  uint32_t message = 0;

  // A machine without message interrupts, or one that has run out, throws and reaches user mode as
  // an errno through the dispatcher.
  auto created = Interrupt::createMessage(owner->requester(), owner->translation(), processor,
                                          target, message);
  auto value = InterruptHandle(caller.handles().add(created, InterruptRights::kAll));

  space.copyIn(interrupt, &value, sizeof(value));
  space.copyIn(address, &target, sizeof(target));
  space.copyIn(data, &message, sizeof(message));
  return SystemCallError::kSuccess;
}

SystemCallError interruptAck(InterruptHandle interrupt, uint64_t *arrived) {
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
    return SystemCallError::kAccessDenied;
  }

  // Checked before acknowledging, so a bad pointer leaves the line as it was.
  auto &space = caller.addressSpace();
  if (arrived && !isWritable(space, arrived)) {
    return SystemCallError::kFault;
  }

  auto when = object->acknowledge();
  if (arrived) {
    space.copyIn(arrived, &when, sizeof(when));
  }
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
