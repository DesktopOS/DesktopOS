/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Object system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <cstring>
#include <kernel/observer.h>
#include <kernel/port.h>

// The kernel side of common-include/base/system/object.h.
namespace desktop::kernel::syscall {

SystemCallError objectWaitAsync(Handle object, PortHandle port, uintptr_t key, uint32_t signals,
                                uint32_t options) {
  // Bindings are recorded against the handle they were made through, so closing the handle releases
  // them. A reserved handle occupies no slot and is never closed, so there is nothing to record
  // against; callers duplicate the reserved handle and wait on the duplicate.
  if (isReserved(object)) {
    return SystemCallError::kInvalid;
  }

  auto slot = slotOf(object);
  auto portSlot = slotOf(port);
  if (!slot || !portSlot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  auto &handles = caller.handles();

  // Untyped, since this is given a handle of unknown type. Its signals say whether it can be
  // watched.
  HandleRights rights;
  auto source = handles.lookup(slot, rights);
  if (!source) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, CommonRights::kObserve)) {
    return SystemCallError::kAccessDenied;
  }

  // A binding watching nothing the object can raise would never fire, so it is refused rather than
  // accepted as a silent no-op. Other bits in the mask are ignored, so one mask can serve objects
  // of several types.
  if (!(signals & source->supportedSignals()) || (options & ~(kWaitOnce | kWaitEdge))) {
    return SystemCallError::kInvalid;
  }

  PortRights portRights;
  auto target = handles.lookup<Port>(portSlot, portRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(portRights, PortRights::kSend)) {
    return SystemCallError::kAccessDenied;
  }

  // The binding's storage, packet included, so nothing after this allocates and an existing binding
  // can always report.
  ObserverRef observer(new Observer(source, target, key, signals, options));

  // Charged to the process making the binding, which otherwise could make them without bound.
  if (!observer->kernelCharge().take(caller.addressSpace().account(), sizeof(Observer))) {
    return SystemCallError::kNoMemory;
  }

  // Recorded against the handle before it is registered with the source, so it cannot report until
  // the call is sure to succeed: the caller releases what it keeps for the key when told the call
  // failed, and a packet then would arrive for a key that means nothing.
  //
  // Look up the slot again rather than assuming it: nothing held the table above, so another thread
  // may have closed the handle, and a binding recorded against a reused slot would be canceled by
  // whoever closes the new handle. Failing here, the binding was never registered and is dropped.
  if (!handles.bind(slot, *observer)) {
    return SystemCallError::kBadFile;
  }

  // Closing the handle from here cancels the binding and sends its last packet, so the call has
  // succeeded even if that happens before the binding is registered; observe then registers
  // nothing, rather than leaving the source a binding no handle can cancel.
  source->observe(*observer);
  return SystemCallError::kSuccess;
}

SystemCallError objectWaitCancel(Handle object, PortHandle port, uintptr_t key) {
  // Nothing can be bound through a reserved handle.
  if (isReserved(object)) {
    return SystemCallError::kInvalid;
  }

  auto slot = slotOf(object);
  auto portSlot = slotOf(port);
  if (!slot || !portSlot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  auto &handles = caller.handles();

  PortRights portRights;
  auto target = handles.lookup<Port>(portSlot, portRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  auto observer = handles.unbind(slot, target.get(), key);
  if (!observer) {
    return SystemCallError::kNotFound;
  }

  // No last packet, unlike when a handle is closed: the caller asked for the binding back and
  // already knows it is over, and a packet would arrive after the caller released whatever it kept
  // for that key.
  //
  // A packet already queued cannot be recalled (that would mean taking the port's queue lock in the
  // opposite order to receive), so the caller is told to expect it.
  return observer->detach() ? SystemCallError::kSuccess : SystemCallError::kAlready;
}

SystemCallError objectSignals(Handle object, uint32_t *signals) {
  // A reserved handle names the caller itself, which is running and so has nothing to report.
  if (isReserved(object)) {
    return SystemCallError::kInvalid;
  }

  auto slot = slotOf(object);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();
  if (!isWritable(space, signals)) {
    return SystemCallError::kFault;
  }

  HandleRights rights;
  auto source = caller.handles().lookup(slot, rights);
  if (!source) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, CommonRights::kObserve)) {
    return SystemCallError::kAccessDenied;
  }

  auto value = source->signals();
  space.copyIn(signals, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError objectInfo(Handle object, ObjectInfo *info) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();
  if (!isWritable(space, info)) {
    return SystemCallError::kFault;
  }

  // Reserved handles resolve like any other, so a process can ask its own ID.
  HandleRights rights;
  auto target = resolveAny(caller, object, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Zeroed whole, union included, so nothing from the kernel stack reaches the caller through a
  // member the type leaves unwritten or through padding.
  ObjectInfo result;
  memset(&result, 0, sizeof(result));
  result.id = target->id();
  result.rights = rights;
  result.type = target->type();
  target->fillInfo(result);

  space.copyIn(info, &result, sizeof(result));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
