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

// Whether a protection value names a way a mapping can be reached. Asked as a number rather than
// by casting first, because the value came from user memory and need not be one the enumeration
// has. kNoAccess sits below the floor deliberately: the entry it asks for is one every access
// faults on, which is what leaving the addresses unmapped already does, and a page table entry
// cannot encode it.
static bool isProtection(long value) {
  return (value >= static_cast<long>(MemoryPermissions::kRead)) &&
         (value <= static_cast<long>(MemoryPermissions::kReadWriteExecute));
}

// The cache attribute a mapping of a pageset may ask for, which for now is the one the memory
// already has. Every page an anonymous pageset produces is also in the kernel's direct map as
// write-back, and the kernel reads user memory through that map rather than through the mapping --
// so a second view of the same page with a different type is two views that need not agree. The
// other attributes belong to a pageset over memory that is not RAM, which is where they will mean
// something the direct map does not contradict.
static bool isCache(long value) { return value == static_cast<long>(MemoryCache::kWriteBack); }

SystemCallError vmarMap(const VmarMapRequest *request, uintptr_t *start) {
  auto &caller = *currentPcb()->currentProcess;
  auto &callerSpace = caller.addressSpace();

  // The out parameter first, and the request into the kernel's own memory before anything reads
  // it: it sits in memory another thread of the caller can write, so what is checked below and
  // what is acted on have to be the same bytes rather than the same address.
  if (!isWritable(callerSpace, start)) {
    return SystemCallError::kAccess;
  }

  VmarMapRequest local;
  if (!isReadable(callerSpace, request, sizeof(*request)) ||
      !callerSpace.copyOut(&local, request, sizeof(local))) {
    return SystemCallError::kAccess;
  }

  auto vmarSlot = slotOf(local.vmar);
  auto pagesetSlot = slotOf(local.pageset);
  if (!vmarSlot || !pagesetSlot) {
    return SystemCallError::kBadFile;
  }

  if (!local.size || !isProtection(local.protection) || !isCache(local.cacheAttributes)) {
    return SystemCallError::kInvalid;
  }

  auto reservation = caller.handles().lookup<Vmar>(vmarSlot);
  auto pageset = caller.handles().lookup<Pageset>(pagesetSlot);
  if (!reservation || !pageset) {
    return SystemCallError::kBadFile;
  }

  // An unaligned start or pageset offset, a window running off the end of the pageset, a region
  // outside the reservation and an overlap that is not already this same mapping all throw, and
  // reach user mode as an errno through the dispatcher.
  auto address = reservation->space().mapIn(*reservation, local.requestedStart, local.size,
                                            static_cast<MemoryPermissions>(local.protection),
                                            static_cast<MemoryCache>(local.cacheAttributes),
                                            std::move(pageset), local.pagesetOffset);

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
