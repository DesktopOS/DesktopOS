/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual memory address range system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <internal/vmar.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/vmar.h.
//
// The address space a call works on is the one its handle names, which is not necessarily the
// caller's: processCreate hands a creator an AddressSpaceHandle for what it created, so a loader
// outside the kernel builds another process's memory through these. Nothing below reaches for
// currentPcb to find an address space, only to find the handle table and the pointers to check.
namespace desktop::kernel::syscall {

SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size, uintptr_t *start,
                            VmarHandle *vmar) {
  auto slot = slotOf(addressSpace);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentPcb()->currentProcess;
  auto &callerSpace = caller.addressSpace();

  // Both out parameters before anything is reserved, and before any lock is taken. The handle is
  // the only name for the reservation, so one that could not be reported is one nothing could ever
  // release -- and proving a pointer writable can itself produce a page, which takes the lock the
  // reservation below wants.
  if (!isWritable(callerSpace, start) || !isWritable(callerSpace, vmar)) {
    return SystemCallError::kAccess;
  }

  auto target = caller.handles().lookup<AddressSpace>(slot);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // The kernel's own address space has no arena and would fail below anyway, but refusing it here
  // says why: a reservation in the upper half is not a request that went wrong.
  if (target->isSystem()) {
    return SystemCallError::kInvalid;
  }

  VmarRef reservation;
  auto address = target->reserve(size, reservation);
  if (!address) {
    return SystemCallError::kNoMemory;
  }

  // No unwinding if this throws. The reference here is the only one, so letting go of it releases
  // the reservation's addresses on the way out.
  auto value = VmarHandle(caller.handles().add(reservation));

  callerSpace.copyIn(start, &address, sizeof(address));
  callerSpace.copyIn(vmar, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError vmarAlloc(VmarHandle vmar, uintptr_t requestedStart, size_t size,
                          uintptr_t *start) {
  auto slot = slotOf(vmar);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentPcb()->currentProcess;
  auto &callerSpace = caller.addressSpace();

  // Checked against the caller's address space, while the allocation happens in the one the
  // reservation is in. The two are the same only when a process is allocating for itself.
  if (!isWritable(callerSpace, start)) {
    return SystemCallError::kAccess;
  }

  auto reservation = caller.handles().lookup<Vmar>(slot);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  // A region outside the reservation, an unaligned start and an overlap that is not already the
  // same kind of memory all throw, and reach user mode as an errno through the dispatcher.
  auto address = reservation->space().allocateIn(*reservation, requestedStart, size);
  if (!address) {
    return SystemCallError::kNoMemory;
  }

  callerSpace.copyIn(start, &address, sizeof(address));
  return SystemCallError::kSuccess;
}

SystemCallError vmarFree(VmarHandle vmar, uintptr_t start, size_t size) {
  auto slot = slotOf(vmar);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto reservation = currentPcb()->currentProcess->handles().lookup<Vmar>(slot);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  reservation->space().releaseIn(*reservation, start, size);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
