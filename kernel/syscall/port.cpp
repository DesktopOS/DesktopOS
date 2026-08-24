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

  // The out parameter before anything is created, for the reason pagesetCreate gives: the handle is
  // the only name for what this makes, so one that could not be reported is one nothing could ever
  // close.
  if (!isWritable(space, port)) {
    return SystemCallError::kAccess;
  }

  auto created = Port::create();

  // No unwinding if this throws. The reference here is the only one, so letting go of it destroys
  // the port on the way out.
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

  // Copied out of user memory rather than read through the pointer, so that the type checked below
  // is the type sent: another thread of the caller can write to that memory at any point, and one
  // that could change it after the check would be choosing a type this refuses.
  //
  // Zero initialised, so that the padding the structure carries is zeroes rather than whatever the
  // caller left there, and so the same bytes come back to whoever waits.
  PortPacket local = {};
  if (!isReadable(space, packet, sizeof(*packet)) ||
      !copyFromUserAddressSpace(space.root(), &local, packet, sizeof(*packet))) {
    return SystemCallError::kAccess;
  }

  // The whole of what reserves the other types for the kernel. A kernel sender reaches Port::send
  // directly and does not pass through here, so this is the only place a type is refused.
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

  // A full port, which is the sender's to act on: its reader has stopped keeping up.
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

  // Minus one is the unbounded wait and zero takes only what is already there. Anything below is
  // refused rather than treated as one of them.
  if (timeout < -1) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, count)) {
    return SystemCallError::kAccess;
  }

  // Copied out of user memory rather than read through the pointer, for the reason portSend copies
  // its packet: another thread of the caller can write to that memory at any point, and a length
  // that changed after it was checked would be one this proved nothing about.
  size_t requested = 0;
  if (!copyFromUserAddressSpace(space.root(), &requested, count, sizeof(requested))) {
    return SystemCallError::kAccess;
  }

  // Room for nothing is a call that could never report anything, rather than a wait for a packet
  // with nowhere to put it.
  if (!requested) {
    return SystemCallError::kInvalid;
  }

  requested = std::min(requested, Port::kMaxBatch);

  // The whole array, before the wait, so that a caller that named memory it cannot write is told so
  // without anything being taken off the queue to tell it -- and so the pages a reservation
  // promised are produced now rather than after a wait that may last as long as the caller asked.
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

  // Whatever this thread was holding, it is asking for the next thing now. Cleared before the wait
  // rather than after it, so a thread parked here is not one a page fault will refuse.
  currentThread()->setServicingPager(false);

  auto taken = target->claimPackets(requested, timeout);
  if (!taken) {
    return SystemCallError::kNotReady;
  }

  // Asked again, because a wait lasts as long as the caller asked it to and the reservation the
  // array is in can be released while it does. Nothing has left the queues yet, so a caller that
  // can no longer be written to hands its claims back and has taken nothing -- which is what makes
  // this all or nothing without a slot held back for packets in flight, because there are none.
  if (!isWritable(space, packets, taken * sizeof(*packets))) {
    target->giveBack(taken);
    return SystemCallError::kAccess;
  }

  Port::Delivery deliveries[Port::kMaxBatch];
  target->take(deliveries, taken);

  for (size_t i = 0; i < taken; ++i) {
    space.copyIn(&packets[i], &deliveries[i].packet, sizeof(PortPacket));
  }

  // Once they have really been delivered, so that a binding is offered its source again only after
  // the packet saying it was ready has reached the caller.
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
