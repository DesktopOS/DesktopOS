/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
  if (size && !isReadable(space, address, size)) {
    return SystemCallError::kAccess;
  }
  writebackDataCache(address, size);
  return SystemCallError::kSuccess;
}

SystemCallError cacheInvalidate(void *address, size_t size) {
  auto &space = currentProcess()->addressSpace();
  if (size && !isReadable(space, address, size)) {
    return SystemCallError::kAccess;
  }
  invalidateDataCache(address, size);
  return SystemCallError::kSuccess;
}

SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size, uintptr_t *start,
                            VmarHandle *vmar) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &callerSpace = caller.addressSpace();

  // Validate both out parameters before reserving anything or taking a lock. The handle is the only
  // reference to the reservation, so failing to report it would leak it; and validating a pointer
  // can fault in a page, which takes the lock the reservation needs.
  if (!isWritable(callerSpace, start) || !isWritable(callerSpace, vmar)) {
    return SystemCallError::kAccess;
  }

  // start is both the requested address (in) and the reserved address (out). Copied into kernel
  // memory before use, as vmarMap does with its request block, since another thread of the caller
  // can modify it.
  uintptr_t requestedStart;
  if (!callerSpace.copyOut(&requestedStart, start, sizeof(requestedStart))) {
    return SystemCallError::kAccess;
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
    return SystemCallError::kAccess;
  }

  // The kernel's address space has no arena and would fail below anyway, but refusing here gives
  // the right reason.
  if (target->isSystem()) {
    return SystemCallError::kInvalid;
  }

  // An unaligned address, one outside the arena, and one already in use all throw, and reach user
  // mode as an errno through the dispatcher.
  VmarRef reservation;
  auto address = target->reserve(requestedStart, size, reservation);
  if (!address) {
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

// Whether a value is a valid protection. Checked as a number before casting, since it comes from
// user memory and may not be a valid enumerator.
static bool isProtection(long value) {
  return (value >= static_cast<long>(MemoryPermissions::kNoAccess)) &&
         (value <= static_cast<long>(MemoryPermissions::kReadWriteExecute));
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

SystemCallError vmarAlloc(VmarHandle vmar, uintptr_t requestedStart, size_t size, long protection,
                          uintptr_t *start) {
  auto slot = slotOf(vmar);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size || !isProtection(protection)) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &callerSpace = caller.addressSpace();

  // Validated against the caller's address space, while the allocation happens in the
  // reservation's. They are the same only when a process allocates for itself.
  if (!isWritable(callerSpace, start)) {
    return SystemCallError::kAccess;
  }

  VmarRights rights;
  auto reservation = caller.handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  // Requires kAlloc to add to the reservation, plus the rights for the requested access. An
  // inaccessible allocation only needs kAlloc.
  auto permissions = static_cast<MemoryPermissions>(protection);
  if (!hasRights(rights, VmarRights::kAlloc | rightsFor<VmarRights>(permissions))) {
    return SystemCallError::kAccess;
  }

  // A range outside the reservation, an unaligned start, an overlap that is not already local
  // memory, and a writable pageset mapping in the way all throw, and reach user mode as an errno
  // through the dispatcher.
  auto address = reservation->space().allocateIn(*reservation, requestedStart, size, permissions);
  if (!address) {
    return SystemCallError::kNoMemory;
  }

  callerSpace.copyIn(start, &address, sizeof(address));
  return SystemCallError::kSuccess;
}

// Whether the value is a valid cache attribute. Whether a given pageset allows it is checked after
// the lookup in vmarMap.
static bool isCache(long value) {
  switch (static_cast<MemoryCache>(value)) {
  case MemoryCache::kStrongUncacheable:
  case MemoryCache::kUncacheable:
  case MemoryCache::kWriteCombining:
  case MemoryCache::kWriteThrough:
  case MemoryCache::kWriteBack:
    return true;
  }

  return false;
}

SystemCallError vmarMap(const VmarMapRequest *request, uintptr_t *start) {
  auto &caller = *currentProcess();
  auto &callerSpace = caller.addressSpace();

  // Validate the out parameter, and copy the request into kernel memory before reading it: another
  // thread of the caller can modify it, so what is checked must be the same bytes that are used.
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

  VmarRights vmarRights;
  PagesetRights pagesetRights;
  auto reservation = caller.handles().lookup<Vmar>(vmarSlot, vmarRights);
  auto pageset = caller.handles().lookup<Pageset>(pagesetSlot, pagesetRights);
  if (!reservation || !pageset) {
    return SystemCallError::kBadFile;
  }

  // Both handles must allow the access: a mapping is a pageset's pages at a VMAR's addresses, and
  // either can forbid it. A read-only pageset stays read-only wherever it is mapped, and a VMAR
  // that may not hold executable memory cannot gain it from an executable pageset.
  auto protection = static_cast<MemoryPermissions>(local.protection);
  if (!hasRights(vmarRights, rightsFor<VmarRights>(protection) | VmarRights::kAlloc) ||
      !hasRights(pagesetRights, rightsFor<PagesetRights>(protection))) {
    return SystemCallError::kAccess;
  }

  // Only write-back is allowed for pages the kernel's direct map also covers. The direct map is
  // write-back, the kernel reads user memory through it, and two mappings of one page with
  // different cache types are architecturally undefined on both ports.
  //
  // A pageset over non-RAM memory has no second mapping, so other attributes are allowed there;
  // this is how device registers are mapped.
  auto cache = static_cast<MemoryCache>(local.cacheAttributes);
  if (!pageset->allowsCache(cache)) {
    return SystemCallError::kInvalid;
  }
  if (pageset->revoked()) {
    return SystemCallError::kCanceled;
  }
  if ((cache != MemoryCache::kWriteBack) && pageset->directMapped()) {
    return SystemCallError::kInvalid;
  }

  // An unaligned start or pageset offset, a mapping past the end of the pageset, a range outside
  // the reservation, and an overlap that is not the same mapping all throw, and reach user mode as
  // an errno through the dispatcher.
  auto address = reservation->space().mapIn(*reservation, local.requestedStart, local.size,
                                            static_cast<MemoryPermissions>(local.protection), cache,
                                            std::move(pageset), local.pagesetOffset);

  if (!address) {
    return SystemCallError::kNoMemory;
  }

  callerSpace.copyIn(start, &address, sizeof(address));
  return SystemCallError::kSuccess;
}

SystemCallError vmarProtect(VmarHandle vmar, uintptr_t start, size_t size, long protection) {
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
  auto permissions = static_cast<MemoryPermissions>(protection);
  if (!hasRights(rights, rightsFor<VmarRights>(permissions))) {
    return SystemCallError::kAccess;
  }

  // The reservation validates every span and prepares the full replacement before changing
  // anything. False is the only non-exceptional failure: some page in the range is not mapped.
  if (!reservation->space().protectIn(*reservation, start, size, permissions)) {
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

  // Only the end of a long name is kept, so only the end is read.
  if (nameLength >= kVmarLabelLength) {
    name += nameLength - (kVmarLabelLength - 1);
    nameLength = kVmarLabelLength - 1;
  }

  // Copied into kernel memory before the lock is taken: reading user memory can fault, and the
  // fault takes the same lock.
  char local[kVmarLabelLength];
  if (nameLength && (!isReadable(callerSpace, name, nameLength) ||
                     !callerSpace.copyOut(local, name, nameLength))) {
    return SystemCallError::kAccess;
  }

  VmarRights rights;
  auto reservation = caller.handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, VmarRights::kAlloc)) {
    return SystemCallError::kAccess;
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
} // namespace desktop::kernel::syscall
