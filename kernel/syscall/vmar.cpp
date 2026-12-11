/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtual memory address range system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/vmar.h>

// The kernel side of common-include/base/system/vmar.h.
//
// Calls operate on the address space their handle names, which need not be the caller's:
// processCreate gives the creator an AddressSpaceHandle, so a user-mode loader builds another
// process's memory with these. The caller's own address space is named by kCurrentAddressSpace and
// resolved like any other handle; the calling process is only used to find the handle table and
// check pointers.
namespace desktop::kernel::syscall {

SystemCallError cacheWriteback(const void *address, size_t size) {
  auto &space = currentProcess()->addressSpace();
  return space.maintainDataCache(address, size, false) ? SystemCallError::kSuccess
                                                       : SystemCallError::kFault;
}

SystemCallError cacheInvalidate(void *address, size_t size) {
  auto &space = currentProcess()->addressSpace();
  return space.maintainDataCache(address, size, true) ? SystemCallError::kSuccess
                                                      : SystemCallError::kFault;
}

SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size, size_t alignment,
                            uintptr_t *start, VmarHandle *vmar) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &callerSpace = caller.addressSpace();

  // Validate both out parameters before reserving anything or taking a lock. The handle is the only
  // reference to the reservation, so failing to report it would leak it; and validating a pointer
  // can fault in a page, which takes the lock the reservation needs.
  if (!isWritable(callerSpace, start) || !isWritable(callerSpace, vmar)) {
    return SystemCallError::kFault;
  }

  // start is both the requested address (in) and the reserved address (out). Copied into kernel
  // memory before use, as vmarMap does with its request block, since another thread of the caller
  // can modify it.
  uintptr_t requestedStart;
  if (!callerSpace.copyOut(&requestedStart, start, sizeof(requestedStart))) {
    return SystemCallError::kFault;
  }

  // kCurrentAddressSpace for a program reserving in its own memory (the common case); a handle for
  // a loader building another process.
  AddressSpaceRights spaceRights;
  auto target = resolve(caller, addressSpace, spaceRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Reserving addresses adds to the address space's layout, which requires kAlloc; a handle meant
  // only for reaching existing mappings cannot.
  if (!hasRights(spaceRights, AddressSpaceRights::kAlloc)) {
    return SystemCallError::kAccessDenied;
  }

  // The kernel's address space has no arena and would fail below anyway, but refusing here gives
  // the right reason.
  if (target->isSystem()) {
    return SystemCallError::kInvalid;
  }

  // An unaligned address, an alignment that is not a power of two, an address outside the arena,
  // and one already in use all throw, and reach user mode as an errno through the dispatcher.
  VmarRef reservation;
  auto address = target->reserve(requestedStart, size, alignment, reservation);
  if (!address) {
    return SystemCallError::kNoMemory;
  }

  // Charged to the address space reserved in. Page tables it comes to need are counted as that
  // address space's table pages instead.
  if (!reservation->kernelCharge().take(target->account(), sizeof(Vmar))) {
    return SystemCallError::kNoMemory;
  }

  // The reservation handle carries at most the address space handle's rights, so a restricted
  // address space handle restricts everything built under it: without kExecute, no reservation made
  // through it and no mapping in one can ever be executable.
  //
  // This is the only conversion between two kinds of rights, so it goes through sharedRights rather
  // than a cast: the two enumerations agree on the meaning and bit of read, write, execute and
  // alloc, and that is stated in one place.
  auto rights = sharedRights<VmarRights>(spaceRights);

  // No unwinding needed if this throws: the local reference is the only one, so dropping it
  // releases the reservation.
  auto value = VmarHandle(caller.handles().add(reservation, rights));

  callerSpace.copyIn(start, &address, sizeof(address));
  callerSpace.copyIn(vmar, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

// The rights a handle needs for a mapping with this protection. MemoryPermissions lists
// combinations rather than bits, so the two are related by this function rather than a cast.
// kNoAccess maps to kNone.
//
// One template for both VMAR and pageset rights, since only the rights type differs.
template <RightsSet T> static T rightsFor(MemoryPermissions protection) {
  switch (protection) {
  case MemoryPermissions::kNoAccess:
    return T::kNone;
  case MemoryPermissions::kReadWrite:
    return T::kRead | T::kWrite;
  case MemoryPermissions::kReadExecute:
    return T::kRead | T::kExecute;
  case MemoryPermissions::kReadWriteExecute:
    return T::kRead | T::kWrite | T::kExecute;
  default:
    return T::kRead;
  }
}

// The rights an allocation of anonymous memory needs: those for its protection, and for reading and
// writing up to its ceiling. Execute in the ceiling is not checked here, since whether anonymous
// memory may become executable is decided when vmarProtect asks for it, through whatever handle
// that is.
static VmarRights allocationRights(MemoryPermissions protection, MemoryPermissions ceiling) {
  return VmarRights::kAlloc | rightsFor<VmarRights>(protection) |
         (rightsFor<VmarRights>(ceiling) & ~VmarRights::kExecute);
}

SystemCallError vmarAlloc(const VmarAllocRequest *request, uintptr_t *start) {
  auto &caller = *currentProcess();
  auto &callerSpace = caller.addressSpace();

  // Validated against the caller's address space, while the allocation happens in the
  // reservation's. They are the same only when a process allocates for itself. The request is
  // copied first, as vmarMap's is, since another thread of the caller can change it.
  if (!isWritable(callerSpace, start)) {
    return SystemCallError::kFault;
  }

  VmarAllocRequest local;
  if (!callerSpace.copyOut(&local, request, sizeof(local))) {
    return SystemCallError::kFault;
  }

  auto slot = slotOf(local.vmar);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!local.size || !isProtection(local.protection) || !isProtection(local.maximumProtection) ||
      (local.options & ~(kVmarReplace | kVmarExclusive)) ||
      ((local.options & kVmarReplace) && (local.options & kVmarExclusive))) {
    return SystemCallError::kInvalid;
  }

  VmarRights rights;
  auto reservation = caller.handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, allocationRights(local.protection, local.maximumProtection))) {
    return SystemCallError::kAccessDenied;
  }

  // A guest's memory is pagesets only: the sweeps that compress anonymous memory, and the choice of
  // a process to end, look at processes' address spaces.
  if (reservation->space().isGuest()) {
    return SystemCallError::kInvalid;
  }

  // A range outside the reservation, an unaligned start, a bad alignment, a ceiling below the
  // protection, an overlap the options do not allow, and a writable pageset mapping in the way all
  // throw, and reach user mode as an errno through the dispatcher.
  auto address = reservation->space().allocateIn(*reservation, local.requestedStart, local.size,
                                                 local.protection, local.maximumProtection,
                                                 local.alignment, local.options);
  if (!address) {
    return SystemCallError::kNoMemory;
  }

  callerSpace.copyIn(start, &address, sizeof(address));
  return SystemCallError::kSuccess;
}

SystemCallError vmarMap(const VmarMapRequest *request, uintptr_t *start) {
  auto &caller = *currentProcess();
  auto &callerSpace = caller.addressSpace();

  // Validate the out parameter, and copy the request into kernel memory before reading it: another
  // thread of the caller can modify it, so what is checked must be the same bytes that are used.
  if (!isWritable(callerSpace, start)) {
    return SystemCallError::kFault;
  }

  VmarMapRequest local;
  if (!callerSpace.copyOut(&local, request, sizeof(local))) {
    return SystemCallError::kFault;
  }

  auto vmarSlot = slotOf(local.vmar);
  auto pagesetSlot = slotOf(local.pageset);
  if (!vmarSlot || !pagesetSlot) {
    return SystemCallError::kBadFile;
  }

  auto image = (local.options & kVmarImage) != 0;
  if (!local.size || !isProtection(local.protection) || !isProtection(local.maximumProtection) ||
      !isCache(local.cache) || (local.options & ~kVmarImage) ||
      (image && hasRights(rightsFor<VmarRights>(local.maximumProtection), VmarRights::kWrite))) {
    return SystemCallError::kInvalid;
  }

  VmarRights vmarRights;
  PagesetRights pagesetRights;
  auto reservation = caller.handles().lookup<Vmar>(vmarSlot, vmarRights);
  auto pageset = caller.handles().lookup<Pageset>(pagesetSlot, pagesetRights);
  if (!reservation || !pageset) {
    return SystemCallError::kBadFile;
  }

  // Both handles must allow every access the mapping may ever have: a mapping is a pageset's pages
  // at a VMAR's addresses, and either can forbid it. A read-only pageset stays read-only wherever
  // it is mapped, and a VMAR that may not hold executable memory cannot gain it from an executable
  // pageset. The ceiling includes the protection, which Vmar::map checks.
  //
  // An image mapping keeps the pageset from being written, so it needs the right to place code: a
  // process that may only read a file cannot stop others writing it.
  //
  // In a guest's memory, execute is the guest's own: no program of this system can run the page, so
  // the pageset need not allow it.
  auto ceiling = local.maximumProtection;
  auto guest = reservation->space().isGuest();
  auto pagesetNeeds = rightsFor<PagesetRights>(ceiling);
  if (guest) {
    pagesetNeeds = pagesetNeeds & ~PagesetRights::kExecute;
  }
  if (guest && image) {
    return SystemCallError::kInvalid;
  }
  if (!hasRights(vmarRights, rightsFor<VmarRights>(ceiling) | VmarRights::kAlloc) ||
      !hasRights(pagesetRights, pagesetNeeds) ||
      (image && !hasRights(vmarRights, VmarRights::kExecute))) {
    return SystemCallError::kAccessDenied;
  }

  // Only write-back is allowed for pages the kernel's direct map also covers. The direct map is
  // write-back, the kernel reads user memory through it, and two mappings of one page with
  // different cache types are architecturally undefined on both ports.
  //
  // A pageset over non-RAM memory has no second mapping, so other attributes are allowed there;
  // this is how device registers are mapped.
  auto cache = local.cache;
  if (!pageset->allowsCache(cache)) {
    return SystemCallError::kInvalid;
  }
  if (pageset->revoked()) {
    return SystemCallError::kCanceled;
  }
  if ((cache != MemoryCache::kWriteBack) && pageset->directMapped()) {
    return SystemCallError::kInvalid;
  }

  // An unaligned start or pageset offset, a ceiling below the protection, a mapping past the end of
  // the pageset, a range outside the reservation, an overlap that is not the same mapping, and an
  // image mapping and a writable one of the same pageset all throw, and reach user mode as an errno
  // through the dispatcher.
  auto address =
      reservation->space().mapIn(*reservation, local.requestedStart, local.size, local.protection,
                                 ceiling, cache, pageset, local.pagesetOffset, image);

  if (!address && !guest) {
    return SystemCallError::kNoMemory;
  }

  // A pageset whose account closed with no other mapper to move to is charged to whoever maps it
  // next, since pages are produced through mappings: otherwise it could grow charged to nobody.
  // Charged to the address space mapped into, which is not the caller's when a loader builds
  // another process. Does nothing for a pageset already charged.
  if (auto *account = reservation->space().account()) {
    pageset->charge(*account);
  }

  callerSpace.copyIn(start, &address, sizeof(address));
  return SystemCallError::kSuccess;
}

SystemCallError vmarProtect(VmarHandle vmar, uintptr_t start, size_t size,
                            MemoryPermissions protection) {
  auto slot = slotOf(vmar);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size || !isProtection(protection)) {
    return SystemCallError::kInvalid;
  }

  VmarRights rights;
  auto reservation = currentProcess()->handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  // Limited by both the handle's rights and each mapping's ceiling. kAlloc is not required, since
  // this changes existing mappings. A holder with no rights can make the range inaccessible, just
  // as it can release it.
  if (!hasRights(rights, rightsFor<VmarRights>(protection))) {
    return SystemCallError::kAccessDenied;
  }

  // The reservation validates every span and prepares the full replacement before changing
  // anything. False is the only non-exceptional failure: some page in the range is not mapped.
  if (!reservation->space().protectIn(*reservation, start, size, protection)) {
    return SystemCallError::kNotFound;
  }

  return SystemCallError::kSuccess;
}

SystemCallError vmarLabel(VmarHandle vmar, const char *name, size_t nameLength, uintptr_t base) {
  auto slot = slotOf(vmar);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  auto &callerSpace = caller.addressSpace();

  // Only the end of a long name is kept, so only the end is read. Found by address arithmetic,
  // since the caller's pointer and length may run past the end of the address space.
  if (nameLength >= kVmarLabelLength) {
    auto address = reinterpret_cast<uintptr_t>(name);
    auto skipped = nameLength - (kVmarLabelLength - 1);
    if (address + skipped < address) {
      return SystemCallError::kFault;
    }
    name = reinterpret_cast<const char *>(address + skipped);
    nameLength = kVmarLabelLength - 1;
  }

  // Copied into kernel memory before the lock is taken: reading user memory can fault, and the
  // fault takes the same lock.
  char local[kVmarLabelLength];
  if (nameLength && !callerSpace.copyOut(local, name, nameLength)) {
    return SystemCallError::kFault;
  }

  VmarRights rights;
  auto reservation = caller.handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, VmarRights::kAlloc)) {
    return SystemCallError::kAccessDenied;
  }

  reservation->space().labelIn(*reservation, local, nameLength, base);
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

  // No rights are required: releasing addresses is always allowed, so a caller can always give back
  // what it took. The C library releases memory on paths where it cannot know what rights it holds.
  VmarRights rights;
  auto reservation = currentProcess()->handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  (void)rights;

  reservation->space().releaseIn(*reservation, start, size);
  return SystemCallError::kSuccess;
}

SystemCallError vmarDecommit(VmarHandle vmar, uintptr_t start, size_t size) {
  auto slot = slotOf(vmar);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  VmarRights rights;
  auto reservation = currentProcess()->handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  // Unlike releasing, which leaves addresses that fault, this leaves memory that reads as zero, so
  // it is a write to everything in the range.
  if (!hasRights(rights, VmarRights::kWrite)) {
    return SystemCallError::kAccessDenied;
  }

  if (!reservation->space().decommitIn(*reservation, start, size)) {
    return SystemCallError::kNotFound;
  }

  return SystemCallError::kSuccess;
}

SystemCallError vmarLazyFree(VmarHandle vmar, uintptr_t start, size_t size) {
  auto slot = slotOf(vmar);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  VmarRights rights;
  auto reservation = currentProcess()->handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  // As vmarDecommit: the memory may come to read as zero.
  if (!hasRights(rights, VmarRights::kWrite)) {
    return SystemCallError::kAccessDenied;
  }

  if (!reservation->space().lazyFreeIn(*reservation, start, size)) {
    return SystemCallError::kNotFound;
  }

  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
