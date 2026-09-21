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
// The address space a call works on is the one its handle names, which is not necessarily the
// caller's: processCreate hands a creator an AddressSpaceHandle for what it created, so a loader
// outside the kernel builds another process's memory through these. The caller's own address space
// is named by kCurrentAddressSpace and resolved like any other handle, so nothing below decides
// which address space to work on by asking which process is running -- it only reaches for the
// caller to find the handle table and the pointers to check.
namespace desktop::kernel::syscall {

SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size, uintptr_t *start,
                            VmarHandle *vmar) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &callerSpace = caller.addressSpace();

  // Both out parameters before anything is reserved, and before any lock is taken. The handle is
  // the only name for the reservation, so one that could not be reported is one nothing could ever
  // release -- and proving a pointer writable can itself produce a page, which takes the lock the
  // reservation below wants.
  if (!isWritable(callerSpace, start) || !isWritable(callerSpace, vmar)) {
    return SystemCallError::kAccess;
  }

  // start carries the address requested in as well as the address reserved out. Read into the
  // kernel's own memory before anything acts on it, for the reason vmarMap reads its request block:
  // it sits in memory another thread of the caller can write.
  uintptr_t requestedStart;
  if (!callerSpace.copyOut(&requestedStart, start, sizeof(requestedStart))) {
    return SystemCallError::kAccess;
  }

  // kCurrentAddressSpace is a program reserving in its own memory, which is the common case; a
  // handle is what a loader building another process passes.
  AddressSpaceRights spaceRights;
  auto target = resolve(caller, addressSpace, spaceRights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Taking addresses out of an address space is putting something into it, which is what kAlloc
  // says: a handle meant only for reaching what is already mapped does not get to add to the
  // layout.
  if (!hasRights(spaceRights, AddressSpaceRights::kAlloc)) {
    return SystemCallError::kAccess;
  }

  // The kernel's own address space has no arena and would fail below anyway, but refusing it here
  // says why: a reservation in the upper half is not a request that went wrong.
  if (target->isSystem()) {
    return SystemCallError::kInvalid;
  }

  // An unaligned address, one outside the arena and one already taken all throw, and reach user
  // mode as an errno through the dispatcher.
  VmarRef reservation;
  auto address = target->reserve(requestedStart, size, reservation);
  if (!address) {
    return SystemCallError::kNoMemory;
  }

  // The reservation is reached through the address space it was taken from, so the handle naming it
  // carries what that handle carried and nothing more. A weakened address space handle therefore
  // weakens everything built under it -- hand out one without kExecute and no VMAR reserved through
  // it, and no mapping placed in one of those, can ever be executable.
  //
  // The one crossing between two kinds of rights in the system, which is why it goes through
  // sharedRights rather than a cast: the two enumerations agree on what read, write, execute and
  // alloc mean and on which bit each is, and that agreement is stated in one place.
  auto rights = sharedRights<VmarRights>(spaceRights);

  // No unwinding if this throws. The reference here is the only one, so letting go of it releases
  // the reservation's addresses on the way out.
  auto value = VmarHandle(caller.handles().add(reservation, rights));

  callerSpace.copyIn(start, &address, sizeof(address));
  callerSpace.copyIn(vmar, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

// Whether a protection value names a way a mapping can be reached. Asked as a number rather than
// by casting first, because the value came from user memory and need not be one the enumeration
// has.
static bool isProtection(long value) {
  return (value >= static_cast<long>(MemoryPermissions::kNoAccess)) &&
         (value <= static_cast<long>(MemoryPermissions::kReadWriteExecute));
}

// The rights a handle has to carry for a mapping to be reachable that way. MemoryPermissions names
// the combinations that exist rather than one bit each, so the two are related by this rather than
// by a cast. kNoAccess produces kNone because it grants no way to reach the memory.
//
// One function for both kinds rather than two the same shape. A protection is a question about
// memory, and a VMAR and a pageset each answer it with rights of their own; what differs between
// them is the enumeration the answer is spelled in.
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

  // Checked against the caller's address space, while the allocation happens in the one the
  // reservation is in. The two are the same only when a process is allocating for itself.
  if (!isWritable(callerSpace, start)) {
    return SystemCallError::kAccess;
  }

  VmarRights rights;
  auto reservation = caller.handles().lookup<Vmar>(slot, rights);
  if (!reservation) {
    return SystemCallError::kBadFile;
  }

  // kAlloc to put something in the reservation, and whichever ways the new memory may be reached.
  // An inaccessible allocation asks only for kAlloc: it claims addresses but conveys no access.
  auto permissions = static_cast<MemoryPermissions>(protection);
  if (!hasRights(rights, VmarRights::kAlloc | rightsFor<VmarRights>(permissions))) {
    return SystemCallError::kAccess;
  }

  // A region outside the reservation, an unaligned start, an overlap that is not already local
  // memory and a writable pageset mapping in the way all throw, and reach user mode as an errno
  // through the dispatcher.
  auto address = reservation->space().allocateIn(*reservation, requestedStart, size, permissions);
  if (!address) {
    return SystemCallError::kNoMemory;
  }

  callerSpace.copyIn(start, &address, sizeof(address));
  return SystemCallError::kSuccess;
}

// Whether the value names a cache attribute at all. Which of them a particular pageset may be
// mapped with is a second question, and one that cannot be asked until the pageset is in hand --
// see the check below the lookup in vmarMap.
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

  VmarRights vmarRights;
  PagesetRights pagesetRights;
  auto reservation = caller.handles().lookup<Vmar>(vmarSlot, vmarRights);
  auto pageset = caller.handles().lookup<Pageset>(pagesetSlot, pagesetRights);
  if (!reservation || !pageset) {
    return SystemCallError::kBadFile;
  }

  // Both handles, because a mapping is a pageset's pages reached at a VMAR's addresses and either
  // one can be the reason it is not allowed to be reached that way. The stronger handle does not
  // make up for the weaker: a read-only pageset stays read-only wherever it is placed, and a VMAR
  // that may not hold executable memory does not start being able to because the pages offered are
  // allowed to be executed somewhere else.
  auto protection = static_cast<MemoryPermissions>(local.protection);
  if (!hasRights(vmarRights, rightsFor<VmarRights>(protection) | VmarRights::kAlloc) ||
      !hasRights(pagesetRights, rightsFor<PagesetRights>(protection))) {
    return SystemCallError::kAccess;
  }

  // Anything but write-back is refused over pages the kernel's direct map also reaches. That map is
  // write-back, the kernel reads user memory through it rather than through this mapping, and two
  // views of one page with two cache types is architecturally undefined on both ports.
  //
  // A pageset over memory that is not RAM has no second view to contradict, which is where the
  // other attributes mean something -- and is the whole of how a device's registers get mapped.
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

  // An unaligned start or pageset offset, a window running off the end of the pageset, a region
  // outside the reservation and an overlap that is not already this same mapping all throw, and
  // reach user mode as an errno through the dispatcher.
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

  // The handle used for this call is one ceiling and the mappings are the other. kAlloc is not
  // asked: this changes how existing memory is reached rather than placing anything new. A holder
  // that may release the range with no rights may likewise make it inaccessible with no rights.
  auto permissions = static_cast<MemoryPermissions>(protection);
  if (!hasRights(rights, rightsFor<VmarRights>(permissions))) {
    return SystemCallError::kAccess;
  }

  // The reservation validates every span and prepares its complete replacement before changing
  // anything. False is the one non-exceptional failure: at least one page names no mapping.
  if (!reservation->space().protectIn(*reservation, start, size, permissions)) {
    return SystemCallError::kNotFound;
  }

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

  // Nothing is asked of the rights. Releasing addresses is the one thing a holder of a VMAR handle
  // may do whatever it carries, so that a caller can always give back what it took; the C library
  // releases memory on paths where it cannot know what it is still allowed to do.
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
