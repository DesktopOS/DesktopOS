/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <internal/port.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/port.h.
namespace desktop::kernel::syscall {

SystemCallError portCreate(PortHandle *port) {
  auto &caller = *currentPcb()->currentProcess;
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

  auto &caller = *currentPcb()->currentProcess;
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

SystemCallError portWait(PortHandle port, PortPacket *packet, int64_t timeout) {
  auto slot = slotOf(port);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  // Minus one is the unbounded wait and zero takes only what is already there. Anything below is
  // refused rather than treated as one of them.
  if (timeout < -1) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentPcb()->currentProcess;
  auto &space = caller.addressSpace();

  // Before the wait, so that a caller that named memory it cannot write is told so without a packet
  // being taken off the queue to tell it.
  if (!isWritable(space, packet)) {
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

  PortPacket local = {};
  if (!target->receive(local, timeout)) {
    return SystemCallError::kNotReady;
  }

  // Asked again, because a wait can last as long as the caller asked it to and the reservation the
  // pointer is in can be released while it does. A packet that cannot be delivered goes back where
  // the next waiter will find it rather than being lost to whoever unmapped their buffer.
  if (!isWritable(space, packet)) {
    target->returnPacket(local);
    return SystemCallError::kAccess;
  }

  space.copyIn(packet, &local, sizeof(local));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
