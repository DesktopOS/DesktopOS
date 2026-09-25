/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
    return SystemCallError::kAccess;
  }

  auto created = Port::create();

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
    return SystemCallError::kAccess;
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
    return SystemCallError::kAccess;
  }

  // A full port means the reader has fallen behind, which the sender can act on.
  if (!target->send(local)) {
    return SystemCallError::kNotReady;
  }

  return SystemCallError::kSuccess;
}

SystemCallError portWait(PortHandle port, PortPacket *packets, size_t *count, int64_t timeout) {
  auto slot = slotOf(port);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  // -1 waits indefinitely and 0 only takes what is queued. Anything lower is refused.
  if (timeout < -1) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, count)) {
    return SystemCallError::kAccess;
  }

  // Copied out of user memory, as portSend copies its packet, so the length cannot change after it
  // is checked.
  size_t requested = 0;
  if (!space.copyOut(&requested, count, sizeof(requested))) {
    return SystemCallError::kAccess;
  }

  // A zero-length array could never receive anything, so it is refused rather than waited on.
  if (!requested) {
    return SystemCallError::kInvalid;
  }

  requested = std::min(requested, Port::kMaxBatch);

  // Validate the whole array before waiting, so a bad buffer is reported without dequeuing
  // anything, and any pages the reservation promised are produced now rather than after a possibly
  // long wait.
  if (!isWritable(space, packets, requested * sizeof(*packets))) {
    return SystemCallError::kAccess;
  }

  PortRights rights;
  auto target = caller.handles().lookup<Port>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, PortRights::kWait)) {
    return SystemCallError::kAccess;
  }

  // The thread is asking for its next packet, so it is no longer servicing a pager request. Cleared
  // before the wait so page faults are not refused while it is parked here.
  currentThread()->setServicingPager(false);

  auto taken = target->claimPackets(requested, timeout);
  if (!taken) {
    return SystemCallError::kNotReady;
  }

  // Validate again, since the wait may be long and the array's reservation may be released
  // meanwhile. Nothing has been dequeued yet, so a caller that can no longer be written to returns
  // its claims having taken nothing. This keeps the call all or nothing without reserving slots for
  // packets in flight.
  if (!isWritable(space, packets, taken * sizeof(*packets))) {
    target->giveBack(taken);
    return SystemCallError::kAccess;
  }

  Port::Delivery deliveries[Port::kMaxBatch];
  target->take(deliveries, taken);

  for (size_t i = 0; i < taken; ++i) {
    space.copyIn(&packets[i], &deliveries[i].packet, sizeof(PortPacket));
  }

  // Rearm bindings only once packets have been delivered, so a source is re-offered only after its
  // ready packet reached the caller.
  target->rearm(deliveries, taken);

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
