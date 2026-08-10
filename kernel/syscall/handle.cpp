/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <cstdint>
#include <private/kernel.h>
#include <private/object.h>
#include <private/process.h>
#include <utility>

// The kernel side of common-include/base/system/handle.h.
namespace desktop::kernel::syscall {

SystemCallError handleClose(Handle value) {
  auto slot = slotOf(value);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  // Releasing the last reference to an object destroys it, so this is the first call that runs code
  // it does not control and the first that can be handed an exception from arbitrary depth. It is
  // written as though it cannot be: the dispatcher's barrier catches whatever a destructor raises.
  if (!currentPcb()->currentProcess->handles().remove(slot)) {
    return SystemCallError::kBadFile;
  }

  return SystemCallError::kSuccess;
}

SystemCallError handleDuplicate(Handle original, HandleRights rights, Handle *duplicate) {
  auto slot = slotOf(original);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentPcb()->currentProcess;
  auto &space = caller.addressSpace();

  // Before the handle is installed, for the reason processCreate gives: a handle that could not be
  // reported is one nothing could ever close.
  if (!isWritable(space, duplicate)) {
    return SystemCallError::kAccess;
  }

  HandleRights held;
  auto object = caller.handles().lookup(slot, held);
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
