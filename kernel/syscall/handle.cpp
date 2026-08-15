/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <cstdint>
#include <utility>

// The kernel side of common-include/base/system/handle.h.
namespace desktop::kernel::syscall {

SystemCallError handleClose(Handle value) {
  // A reserved handle holds no reference and occupies no slot, so there is nothing here to release.
  // Refused rather than tolerated, because succeeding would tell a caller it had let go of
  // something.
  if (isReserved(value)) {
    return SystemCallError::kInvalid;
  }

  auto slot = slotOf(value);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  // Releasing the last reference to an object destroys it, so this is the first call that runs code
  // it does not control and the first that can be handed an exception from arbitrary depth. It is
  // written as though it cannot be: the dispatcher's barrier catches whatever a destructor raises.
  if (!currentProcess()->handles().remove(slot)) {
    return SystemCallError::kBadFile;
  }

  return SystemCallError::kSuccess;
}

SystemCallError handleDuplicate(Handle original, HandleRights rights, Handle *duplicate) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Before the handle is installed, for the reason processCreate gives: a handle that could not be
  // reported is one nothing could ever close.
  if (!isWritable(space, duplicate)) {
    return SystemCallError::kAccess;
  }

  // A reserved handle resolves like any other, which makes this the way a caller turns one into a
  // handle it can close, send or wait on. What it duplicates is the object, so what comes back is
  // an ordinary table handle rather than another reserved value.
  HandleRights held;
  auto object = resolveAny(caller, original, held);
  if (!object) {
    return SystemCallError::kBadFile;
  }

  // Two questions rather than one. The original has to permit being duplicated at all, and what is
  // asked for has to be rights it has: a handle is never the source of one stronger than itself, so
  // rights only ever weaken as they are passed along. Asking for what it already carries is the
  // ordinary case and is not a narrowing.
  //
  // Both are asked of rights whose kind is erased, and neither needs it. kDuplicate is one of the
  // two rights every kind has, at a position they all agree on, and the subset test is the same
  // question whatever the bits mean -- which is why this is the one call that does not have to know
  // what it is looking at.
  if (!hasRights(held, CommonRights::kDuplicate) || !hasRights(held, rights)) {
    return SystemCallError::kAccess;
  }

  auto value = Handle(caller.handles().add(std::move(object), rights));

  space.copyIn(duplicate, &value, sizeof(value));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
