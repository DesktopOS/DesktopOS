/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/port.h>

// The kernel side of common-include/base/system/port.h.
namespace desktop::kernel::syscall {

SystemCallError portCreate(PortHandle *port) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Validate the out parameter before creating anything, as pagesetCreate does: the handle would
  // leak if it could not be reported.
  if (!isWritable(space, port)) {
    return SystemCallError::kFault;
  }

  auto created = Port::create();
  if (!chargeCreated(caller, *created, sizeof(Port) + Port::kMaxPackets * sizeof(PortPacket))) {
    return SystemCallError::kNoMemory;
  }

  // No unwinding needed if this throws: the local reference is the only one, so dropping it
  // destroys the port.
  auto value = PortHandle(caller.handles().add(created, PortRights::kAll));

  space.copyIn(port, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError portSend(PortHandle port, const PortPacket *packet) {
  auto slot = slotOf(port);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Copied out of user memory so the type checked is the type sent; another thread of the caller
  // could change it after the check.
  //
  // Zero-initialized so the structure's padding is zeroes rather than caller leftovers, and waiters
  // get the same bytes.
  PortPacket local = {};
  if (!isReadable(space, packet, sizeof(*packet)) ||
      !space.copyOut(&local, packet, sizeof(*packet))) {
    return SystemCallError::kFault;
  }

  // The only check that reserves the other types for the kernel. Kernel senders call Port::send
  // directly and never pass through here.
  if (local.type != PortPacket::Type::kUser) {
    return SystemCallError::kInvalid;
  }

  PortRights rights;
  auto target = caller.handles().lookup<Port>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, PortRights::kSend)) {
    return SystemCallError::kAccessDenied;
  }

  // A full port means the reader has fallen behind, which the sender can act on.
  if (!target->send(local)) {
    return SystemCallError::kNotReady;
  }

  return SystemCallError::kSuccess;
}

SystemCallError portWait(PortHandle port, PortPacket *packets, size_t *count, uint64_t deadline) {
  auto slot = slotOf(port);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto timeout = timeoutFor(deadline);

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // A zero-length array could never receive anything, so it is refused rather than waited on.
  size_t requested = 0;
  if (auto error = readCapacity(space, count, Port::kMaxBatch, requested);
      error != SystemCallError::kSuccess) {
    return error;
  }

  // Validate the whole array before waiting, so a bad buffer is reported without dequeuing
  // anything, and any pages the reservation promised are produced now rather than after a possibly
  // long wait.
  if (!isWritable(space, packets, requested * sizeof(*packets))) {
    return SystemCallError::kFault;
  }

  PortRights rights;
  auto target = caller.handles().lookup<Port>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, PortRights::kWait)) {
    return SystemCallError::kAccessDenied;
  }

  return waitForPackets(*target, packets, requested, count, timeout);
}

SystemCallError waitForPackets(Port &target, PortPacket *packets, size_t requested, size_t *count,
                               int64_t timeout) {
  auto &space = currentProcess()->addressSpace();

  // The thread is asking for its next packet, so it is no longer servicing a pager request. Cleared
  // before the wait so page faults are not refused while it is parked here.
  currentThread()->setServicingPager(false);

  auto taken = target.claimPackets(requested, timeout);
  if (!taken) {
    return SystemCallError::kTimedOut;
  }

  // Validate again, since the wait may be long and the array's reservation may be released
  // meanwhile. Nothing has been dequeued yet, so a caller that can no longer be written to returns
  // its claims having taken nothing. This keeps the call all or nothing without reserving slots for
  // packets in flight.
  if (!isWritable(space, packets, taken * sizeof(*packets))) {
    target.giveBack(taken);
    return SystemCallError::kFault;
  }

  Port::Delivery deliveries[Port::kMaxBatch];
  target.take(deliveries, taken);

  for (size_t i = 0; i < taken; ++i) {
    space.copyIn(&packets[i], &deliveries[i].packet, sizeof(PortPacket));
  }

  // Rearm bindings only once packets have been delivered, so a source is re-offered only after its
  // ready packet reached the caller.
  target.rearm(deliveries, taken);

  for (size_t i = 0; i < taken; ++i) {
    if (deliveries[i].packet.type == PortPacket::Type::kPager) {
      currentThread()->setServicingPager(true);
      break;
    }
  }

  space.copyIn(count, &taken, sizeof(taken));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
