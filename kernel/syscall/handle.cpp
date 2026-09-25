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
  // A reserved handle holds no reference and occupies no slot, so there is nothing to release.
  // Refused rather than ignored, since success would claim something was released.
  if (isReserved(value)) {
    return SystemCallError::kInvalid;
  }

  auto slot = slotOf(value);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  // Releasing the last reference destroys the object, so this is the first call that runs code it
  // does not control and can receive an exception from any depth. The dispatcher's catch handles
  // whatever a destructor throws.
  if (!currentProcess()->handles().remove(slot)) {
    return SystemCallError::kBadFile;
  }

  return SystemCallError::kSuccess;
}

SystemCallError handleDuplicate(Handle original, HandleRights rights, Handle *duplicate) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Validate before installing the handle, as processCreate does: a handle that cannot be reported
  // leaks.
  if (!isWritable(space, duplicate)) {
    return SystemCallError::kAccess;
  }

  // Reserved handles resolve like any other, so this is how a caller turns one into a handle it can
  // close, send or wait on. The result is an ordinary table handle.
  HandleRights held;
  auto object = resolveAny(caller, original, held);
  if (!object) {
    return SystemCallError::kBadFile;
  }

  // Two checks: the original must allow duplication, and the requested rights must be a subset of
  // its own. A handle never produces a stronger one, so rights only weaken as they are passed
  // along. Requesting the same rights is the normal case.
  //
  // Neither check needs the object type: kDuplicate is one of the two rights every type has, at the
  // same bit, and the subset test is independent of what the bits mean. So this call does not need
  // to know what the handle refers to.
  if (!hasRights(held, CommonRights::kDuplicate) || !hasRights(held, rights)) {
    return SystemCallError::kAccess;
  }

  auto value = Handle(caller.handles().add(std::move(object), rights));

  space.copyIn(duplicate, &value, sizeof(value));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
