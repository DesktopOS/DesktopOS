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
  // A binding is recorded against the handle it was made through, so that closing the handle is
  // what takes it back. A reserved handle occupies no slot and is never closed, so there would be
  // nothing to record it against; a caller that means this duplicates the reserved handle and waits
  // on what it gets back.
  if (isReserved(object)) {
    return SystemCallError::kInvalid;
  }

  auto slot = slotOf(object);
  auto portSlot = slotOf(port);
  if (!slot || !portSlot) {
    return SystemCallError::kBadFile;
  }

  // Where a one-shot binding on a counting source would go, and nothing else is defined yet.
  if (options) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &handles = caller.handles();

  // Kind-blind, because this is handed a handle and is not told what it names. What it needs to
  // know about the object is whether it can be waited on at all, which Object::observe asks.
  HandleRights rights;
  auto source = handles.lookup(slot, rights);
  if (!source) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, CommonRights::kObserve)) {
    return SystemCallError::kAccess;
  }

  PortRights portRights;
  auto target = handles.lookup<Port>(portSlot, portRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(portRights, PortRights::kSend)) {
    return SystemCallError::kAccess;
  }

  // The last thing here that can fail. Everything past it is a splice, which is what makes a
  // binding that exists one that can always report.
  ObserverRef observer(new Observer(source, target, key));

  // Registered with the source before the handle, so that a binding is never on a handle without
  // being on what it watches -- the order the other way round would leave a window where closing
  // the handle found nothing to cancel and the source was left holding it.
  source->observe(*observer);

  // The slot is looked up again rather than assumed, because nothing above was holding the table:
  // another thread of the caller can close the handle while this runs, and a binding recorded
  // against a slot that has since been reused would be cancelled by whoever closes the new handle.
  if (!handles.bind(slot, *observer)) {
    observer->cancel(SystemCallError::kCanceled);
    return SystemCallError::kBadFile;
  }

  return SystemCallError::kSuccess;
}

SystemCallError objectWaitCancel(Handle object, PortHandle port, uintptr_t key) {
  // Nothing can have been bound through one, so there is never anything here to take back.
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

  // No last packet, unlike a binding whose handle was closed: whoever asks for one back already
  // knows it is over, and a packet saying so would arrive after the caller had let go of whatever
  // it was keeping for that key.
  //
  // A packet already queued cannot be recalled -- taking it back would mean reaching into the
  // port's queue while holding what the port's own receive takes in the other order -- so the
  // caller is told to expect it rather than told it was stopped in time.
  return observer->detach() ? SystemCallError::kSuccess : SystemCallError::kNotReady;
}
} // namespace desktop::kernel::syscall
