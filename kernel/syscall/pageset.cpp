/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page set system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/boot_archive.h>
#include <kernel/device_table.h>
#include <kernel/pageset.h>
#include <kernel/system.h>
#include <limits>

// The kernel side of common-include/base/system/pageset.h.
namespace desktop::kernel::syscall {

SystemCallError pagesetCreate(size_t size, PagesetHandle *pageset) {
  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // The out parameter before anything is created, for the reason vmarReserve gives: the handle is
  // the only name for what this makes, so one that could not be reported is one nothing could ever
  // close.
  if (!isWritable(space, pageset)) {
    return SystemCallError::kAccess;
  }

  // A size that overflows the rounding, and one past what a pageset may be, both throw and reach
  // user mode as an errno through the dispatcher.
  auto created = Pageset::createAnonymous(size);

  // No unwinding if this throws. The reference here is the only one, so letting go of it destroys
  // the pageset on the way out.
  auto value = PagesetHandle(caller.handles().add(created, PagesetRights::kAll));

  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreatePhysical(SystemHandle system, uintptr_t address, size_t size,
                                      PagesetHandle *pageset) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  // The whole of what stands between a program and every byte of physical memory, which is why it
  // is asked before any request parameter is acted on: naming an address the kernel is using would
  // hand out the kernel.
  if (!hasRights(rights, SystemRights::kCreatePhysicalPageset)) {
    return SystemCallError::kAccess;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset)) {
    return SystemCallError::kAccess;
  }

  auto created = Pageset::createPhysical(address, size);
  auto value = PagesetHandle(caller.handles().add(created, PagesetRights::kAll));

  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreatePhysicalView(SystemHandle system, uintptr_t address, size_t size,
                                          long cacheAttributes, PagesetHandle *pageset) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, SystemRights::kCreatePhysicalPageset)) {
    return SystemCallError::kAccess;
  }
  if (!size || (cacheAttributes < static_cast<long>(MemoryCache::kStrongUncacheable)) ||
      (cacheAttributes > static_cast<long>(MemoryCache::kWriteBack))) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset)) {
    return SystemCallError::kAccess;
  }

  auto created =
      Pageset::createPhysicalView(address, size, static_cast<MemoryCache>(cacheAttributes));
  auto value = PagesetHandle(caller.handles().add(created, PagesetRights::kAll));
  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetRevoke(PagesetHandle pageset) {
  PagesetRights rights;
  auto target = currentProcess()->handles().lookup<Pageset>(slotOf(pageset), rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, PagesetRights::kRevoke)) {
    return SystemCallError::kAccess;
  }

  target->revokeAll();
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreateContiguous(SystemHandle system, size_t size, uintptr_t addressLimit,
                                        PagesetHandle *pageset, uintptr_t *address) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  // The same authority pagesetCreatePhysical stands behind, and for a related reason: this is the
  // one call that tells a program where memory is, which is the other half of what pointing a
  // device at a buffer takes.
  if (!hasRights(rights, SystemRights::kCreateContiguousPageset)) {
    return SystemCallError::kAccess;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset) || !isWritable(space, address)) {
    return SystemCallError::kAccess;
  }

  // Zero is no bound rather than a bound of zero, which nothing could satisfy.
  auto limit = addressLimit ? static_cast<physaddr_t>(addressLimit) : kNoAddressLimit;

  // A size past the allocator's largest block, and memory it cannot find, both throw and reach user
  // mode as an errno through the dispatcher.
  auto created = Pageset::createContiguous(size, limit);
  auto base = created->address();
  auto value = PagesetHandle(caller.handles().add(created, PagesetRights::kAll));

  space.copyIn(pageset, &value, sizeof(value));
  space.copyIn(address, &base, sizeof(base));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreateScatter(SystemHandle system, size_t size, uintptr_t addressLimit,
                                     PagesetHandle *pageset, uintptr_t *addresses) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kCreateScatterPageset)) {
    return SystemCallError::kAccess;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  // Written without adding kPageSize - 1, so a request near SIZE_MAX cannot wrap while its output
  // extent is being proved. Pageset::roundSize performs the corresponding input validation.
  auto pages = size / kPageSize + ((size % kPageSize) ? 1 : 0);
  if (pages > std::numeric_limits<size_t>::max() / sizeof(*addresses)) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset) || !isWritable(space, addresses, pages * sizeof(*addresses))) {
    return SystemCallError::kAccess;
  }

  auto limit = addressLimit ? static_cast<physaddr_t>(addressLimit) : kNoAddressLimit;
  std::vector<physaddr_t> frames;
  auto created = Pageset::createScatter(size, limit, frames);
  auto value = PagesetHandle(caller.handles().add(created, PagesetRights::kAll));

  static_assert(sizeof(uintptr_t) == sizeof(physaddr_t));
  space.copyIn(addresses, frames.data(), frames.size() * sizeof(frames.front()));
  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetBootArchive(PagesetHandle *pageset, size_t *size) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, pageset) || !isWritable(space, size)) {
    return SystemCallError::kAccess;
  }

  // A machine whose startup does not keep the archive has none to hand out, which is a thing that
  // is missing rather than a request that was wrong.
  if (!BootArchivePageset) {
    return SystemCallError::kNotFound;
  }

  // Less than a pageset may carry, because every caller gets a handle to the same one. A writable
  // mapping of it would change what everyone else reads, and there is nothing to allocate into it:
  // its pages are the bytes the kernel loaded and all of them are already there.
  constexpr auto kArchiveRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                  PagesetRights::kRead | PagesetRights::kExecute;

  auto extent = static_cast<size_t>(BootArchivePageset->getSize());
  auto value = PagesetHandle(caller.handles().add(BootArchivePageset, kArchiveRights));

  space.copyIn(pageset, &value, sizeof(value));
  space.copyIn(size, &extent, sizeof(extent));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetDeviceTable(PagesetHandle *pageset, size_t *size) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, pageset) || !isWritable(space, size)) {
    return SystemCallError::kAccess;
  }

  // A machine whose startup builds no table has none to hand out. Distinct from a table with no
  // devices in it, which is a machine that was asked and had nothing to say.
  if (!DeviceTablePageset) {
    return SystemCallError::kNotFound;
  }

  // No kExecute, unlike the boot archive: nothing is ever run out of a device table. The rest is
  // the same and for the same reason, since this is also one pageset shared by every caller.
  constexpr auto kTableRights =
      PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead;

  auto extent = static_cast<size_t>(DeviceTablePageset->getSize());
  auto value = PagesetHandle(caller.handles().add(DeviceTablePageset, kTableRights));

  space.copyIn(pageset, &value, sizeof(value));
  space.copyIn(size, &extent, sizeof(extent));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetSetVolatile(PagesetHandle pageset, long isVolatile, long *retained) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Proved writable first, because a caller that took the offer back and could not be told whether
  // its memory survived has been given an answer it cannot read.
  if (!isWritable(space, retained)) {
    return SystemCallError::kAccess;
  }

  PagesetRights rights;
  auto target = caller.handles().lookup<Pageset>(slotOf(pageset), rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // kAlloc, because what this governs is whether the pages are there at all -- which is the same
  // question that right already answers for pagesetAlloc.
  if (!hasRights(rights, PagesetRights::kAlloc)) {
    return SystemCallError::kAccess;
  }

  long answer = target->setVolatile(isVolatile != 0) ? 1 : 0;
  space.copyIn(retained, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetResize(PagesetHandle pageset, size_t size) {
  auto slot = slotOf(pageset);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  PagesetRights rights;
  auto target = currentProcess()->handles().lookup<Pageset>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // kAlloc for the same reason pagesetAlloc asks for it: this is more pages appearing, which is a
  // different question from what may be done to the ones that are there.
  if (!hasRights(rights, PagesetRights::kAlloc)) {
    return SystemCallError::kAccess;
  }

  // A size below what the pageset has, one past what a page table may describe, and a pageset whose
  // pages are arithmetic all throw, and reach user mode as an errno through the dispatcher.
  target->resize(size);
  return SystemCallError::kSuccess;
}

SystemCallError pagesetAlloc(PagesetHandle pageset, size_t offset, size_t size) {
  auto slot = slotOf(pageset);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if (!size) {
    return SystemCallError::kInvalid;
  }

  PagesetRights rights;
  auto target = currentProcess()->handles().lookup<Pageset>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Putting pages into a pageset is kAlloc rather than kWrite: what a mapping is allowed to do to
  // the pages that are there and whether more of them may appear are separate questions, and a
  // holder meant to fill a pageset in is not always one meant to be able to write through it.
  if (!hasRights(rights, PagesetRights::kAlloc)) {
    return SystemCallError::kAccess;
  }

  // An unaligned offset and a range running past the end of the pageset both throw, and reach user
  // mode as an errno through the dispatcher. Nothing here touches user memory: what the caller
  // names is an offset into the pageset rather than an address, which is the whole difference
  // between this and vmarAlloc.
  target->allocate(offset, size);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
