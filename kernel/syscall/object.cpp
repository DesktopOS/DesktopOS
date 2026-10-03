/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/observer.h>
#include <kernel/port.h>

// The kernel side of common-include/base/system/object.h.
namespace desktop::kernel::syscall {

SystemCallError objectWaitAsync(Handle object, PortHandle port, uintptr_t key, long options) {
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

  // Untyped, since this is given a handle of unknown type. Object::observe checks whether it can be
  // waited on.
  HandleRights rights;
  auto source = handles.lookup(slot, rights);
  if (!source) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, CommonRights::kObserve)) {
    return SystemCallError::kAccess;
  }

  // An event's options are the bits the binding reports. A binding reporting none would never fire,
  // so a zero mask is refused rather than accepted as a silent no-op. Other sources define no
  // options.
  uint32_t mask = 0;
  if (source->type() == ObjectType::kEvent) {
    if (!options || (static_cast<unsigned long>(options) > UINT32_MAX)) {
      return SystemCallError::kInvalid;
    }

    mask = static_cast<uint32_t>(options);
  } else if (options) {
    return SystemCallError::kInvalid;
  }

  PortRights portRights;
  auto target = handles.lookup<Port>(portSlot, portRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(portRights, PortRights::kSend)) {
    return SystemCallError::kAccess;
  }

  // The last step that can fail. Everything after is a splice, so an existing binding can always
  // report.
  ObserverRef observer(new Observer(source, target, key, mask));

  // Registered with the source before the handle, so a binding is never on a handle without being
  // on its source. The opposite order would leave a window where closing the handle found nothing
  // to cancel and the source kept the binding.
  source->observe(*observer);

  // Look up the slot again rather than assuming it: nothing held the table above, so another thread
  // may have closed the handle, and a binding recorded against a reused slot would be cancelled by
  // whoever closes the new handle.
  if (!handles.bind(slot, *observer)) {
    observer->cancel(SystemCallError::kCanceled);
    return SystemCallError::kBadFile;
  }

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
  return observer->detach() ? SystemCallError::kSuccess : SystemCallError::kNotReady;
}
} // namespace desktop::kernel::syscall
