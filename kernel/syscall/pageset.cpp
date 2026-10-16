/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
namespace {

// The options every creating call takes. kPagesetRevocable is the only one.
bool validOptions(uint32_t options) { return !(options & ~kPagesetRevocable); }
} // namespace

PagesetHandle installPageset(Process &caller, const PagesetRef &created, uint32_t options,
                             PagesetRights limit) {
  if (!chargeCreated(caller, *created, sizeof(Pageset) + created->tableBytes())) {
    throw OutOfMemoryException();
  }

  if (options & kPagesetRevocable) {
    created->makeRevocable();
  }

  // Does nothing for a pageset that holds no allocated memory.
  if (auto *account = caller.addressSpace().account()) {
    created->charge(*account);
  }

  return PagesetHandle(caller.handles().add(created, created->creatorRights() & limit));
}

SystemCallError pagesetCreate(size_t size, uint32_t options, PagesetHandle *pageset) {
  if (!size || !validOptions(options)) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Validate the out parameter before creating anything, as vmarReserve does: the handle would leak
  // if it could not be reported.
  if (!isWritable(space, pageset)) {
    return SystemCallError::kFault;
  }

  // A size that overflows when rounded, or exceeds the pageset limit, throws and reaches user mode
  // as an errno through the dispatcher.
  auto created = Pageset::createAnonymous(size);

  // No unwinding needed if this throws: the local reference is the only one, so dropping it
  // destroys the pageset.
  auto value = installPageset(caller, created, options);

  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCharge(PagesetHandle pageset, ProcessHandle payer) {
  auto &caller = *currentProcess();

  PagesetRights pagesetRights;
  auto charged = caller.handles().lookup<Pageset>(slotOf(pageset), pagesetRights);
  ProcessRights payerRights;
  auto target = resolve(caller, payer, payerRights);
  if (!charged || !target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(payerRights, ProcessRights::kCharge)) {
    return SystemCallError::kAccessDenied;
  }

  // The caller is running, so it still has its account; the payer may not.
  auto from = caller.account();
  auto to = target->account();
  if (!to) {
    return SystemCallError::kPeerClosed;
  }

  switch (charged->transfer(*from, *to)) {
  case Pageset::TransferResult::kMoved:
    return SystemCallError::kSuccess;

  case Pageset::TransferResult::kNotChargeable:
    return SystemCallError::kInvalid;

  case Pageset::TransferResult::kNotPayer:
    return SystemCallError::kAccessDenied;

  case Pageset::TransferResult::kClosed:
    return SystemCallError::kPeerClosed;
  }

  return SystemCallError::kUnexpected;
}

SystemCallError pagesetCreatePhysical(SystemHandle system, uintptr_t address, size_t size,
                                      uint32_t options, PagesetHandle *pageset) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  // This right is what stands between a program and physical memory outside the allocator, so it is
  // checked before any parameter is used: naming an address would otherwise reveal what is there.
  if (!hasRights(rights, SystemRights::kCreatePhysicalPageset)) {
    return SystemCallError::kAccessDenied;
  }

  if (!size || !validOptions(options)) {
    return SystemCallError::kInvalid;
  }

  // Nor does the right reach memory the allocator hands out, which would let a program read or
  // write whatever the kernel or another process later receives there.
  if (containsAllocatableMemory(address, size)) {
    return SystemCallError::kAccessDenied;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset)) {
    return SystemCallError::kFault;
  }

  auto created = Pageset::createPhysical(address, size);
  auto value = installPageset(caller, created, options);

  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreatePhysicalView(SystemHandle system, uintptr_t address, size_t size,
                                          MemoryCache cache, uint32_t options,
                                          PagesetHandle *pageset) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, SystemRights::kCreatePhysicalPageset)) {
    return SystemCallError::kAccessDenied;
  }
  if (!size || !validOptions(options) || !isCache(cache)) {
    return SystemCallError::kInvalid;
  }
  if (containsAllocatableMemory(address, size)) {
    return SystemCallError::kAccessDenied;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset)) {
    return SystemCallError::kFault;
  }

  auto created = Pageset::createPhysicalView(address, size, cache);
  auto value = installPageset(caller, created, options);
  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreateView(PagesetHandle source, size_t offset, size_t size,
                                  MemoryCache cache, uint32_t options, PagesetHandle *view) {
  auto &caller = *currentProcess();

  PagesetRights rights;
  auto parent = caller.handles().lookup<Pageset>(slotOf(source), rights);
  if (!parent) {
    return SystemCallError::kBadFile;
  }

  // A view shows what the source does, so one that cannot be read gives nothing to show.
  if (!hasRights(rights, PagesetRights::kRead)) {
    return SystemCallError::kAccessDenied;
  }

  if (!size || !validOptions(options) || !isCache(cache)) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, view)) {
    return SystemCallError::kFault;
  }

  // A source of the wrong kind, a cache mode it does not allow or a range outside it throws and
  // reaches user mode as an errno through the dispatcher.
  auto created = Pageset::createView(*parent, offset, size, cache);

  // No access the source handle lacks: the view would otherwise write what its holder could only
  // read.
  constexpr auto kAccess = PagesetRights::kRead | PagesetRights::kWrite | PagesetRights::kExecute;
  auto limit = (PagesetRights::kAll & ~kAccess) | (rights & kAccess);
  auto value = installPageset(caller, created, options, limit);
  space.copyIn(view, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetRevoke(PagesetHandle pageset) {
  PagesetRights rights;
  auto target = currentProcess()->handles().lookup<Pageset>(slotOf(pageset), rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }
  // Only a revocable pageset's creator was given kRevoke, so the right alone decides.
  if (!hasRights(rights, PagesetRights::kRevoke)) {
    return SystemCallError::kAccessDenied;
  }

  target->revokeAll();
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreateContiguous(SystemHandle system, size_t size, uintptr_t addressLimit,
                                        uint32_t options, PagesetHandle *pageset,
                                        uintptr_t *address) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  // The same kind of authority as pagesetCreatePhysical: this call tells a program where memory is,
  // which is the other half of pointing a device at a buffer.
  if (!hasRights(rights, SystemRights::kCreateContiguousPageset)) {
    return SystemCallError::kAccessDenied;
  }

  if (!size || !validOptions(options)) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset) || !isWritable(space, address)) {
    return SystemCallError::kFault;
  }

  // Zero means no limit, not a limit of zero.
  auto limit = addressLimit ? static_cast<physaddr_t>(addressLimit) : kNoAddressLimit;

  // A size larger than the allocator's largest block, or memory that cannot be found, throws and
  // reaches user mode as an errno through the dispatcher.
  auto created = Pageset::createContiguous(size, limit);
  auto base = created->address();
  auto value = installPageset(caller, created, options);

  space.copyIn(pageset, &value, sizeof(value));
  space.copyIn(address, &base, sizeof(base));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetCreateScatter(SystemHandle system, size_t size, uintptr_t addressLimit,
                                     uint32_t options, PagesetHandle *pageset,
                                     uintptr_t *addresses) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kCreateScatterPageset)) {
    return SystemCallError::kAccessDenied;
  }

  if (!size || !validOptions(options)) {
    return SystemCallError::kInvalid;
  }

  // Computed without adding kPageSize - 1, so a size near SIZE_MAX cannot wrap while validating the
  // output buffer. Pageset::roundSize validates the size itself.
  auto pages = size / kPageSize + ((size % kPageSize) ? 1 : 0);
  if (pages > std::numeric_limits<size_t>::max() / sizeof(*addresses)) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();
  if (!isWritable(space, pageset) || !isWritable(space, addresses, pages * sizeof(*addresses))) {
    return SystemCallError::kFault;
  }

  auto limit = addressLimit ? static_cast<physaddr_t>(addressLimit) : kNoAddressLimit;
  std::vector<physaddr_t> frames;
  auto created = Pageset::createScatter(size, limit, frames);
  auto value = installPageset(caller, created, options);

  static_assert(sizeof(uintptr_t) == sizeof(physaddr_t));
  space.copyIn(addresses, frames.data(), frames.size() * sizeof(frames.front()));
  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetBootArchive(PagesetHandle *pageset) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, pageset)) {
    return SystemCallError::kFault;
  }

  // A machine whose startup did not keep the archive has none to give out; the archive is missing,
  // not the request wrong.
  if (!BootArchivePageset) {
    return SystemCallError::kNotFound;
  }

  // Fewer rights than a pageset normally carries, since every caller gets a handle to the same one.
  // A writable mapping would change what everyone else reads, and there is nothing to allocate: its
  // pages are the loaded bytes, all present.
  constexpr auto kArchiveRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                  PagesetRights::kRead | PagesetRights::kExecute;

  auto value = PagesetHandle(caller.handles().add(BootArchivePageset, kArchiveRights));

  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetDeviceTable(PagesetHandle *pageset) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, pageset)) {
    return SystemCallError::kFault;
  }

  // A machine whose startup built no table has none to give out. Different from a table with no
  // devices, which means the machine was asked and reported nothing.
  if (!DeviceTablePageset) {
    return SystemCallError::kNotFound;
  }

  // No kExecute, unlike the boot archive, since nothing runs from a device table. Otherwise the
  // same, for the same reason: one pageset shared by every caller.
  constexpr auto kTableRights =
      PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead;

  auto value = PagesetHandle(caller.handles().add(DeviceTablePageset, kTableRights));

  space.copyIn(pageset, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetSetVolatile(PagesetHandle pageset, bool isVolatile, bool *retained) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Validate first: a caller that withdrew the offer but could not be told whether its memory
  // survived would get an answer it cannot read.
  if (!isWritable(space, retained)) {
    return SystemCallError::kFault;
  }

  PagesetRights rights;
  auto target = caller.handles().lookup<Pageset>(slotOf(pageset), rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // kAlloc, because this governs whether the pages exist at all, the same question it answers for
  // pagesetAlloc.
  if (!hasRights(rights, PagesetRights::kAlloc)) {
    return SystemCallError::kAccessDenied;
  }

  bool answer = target->setVolatile(isVolatile);
  space.copyIn(retained, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}

SystemCallError pagesetDiscard(PagesetHandle pageset, size_t offset, size_t size) {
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

  // kWrite rather than kAlloc: the pages stay allocated, and what changes is their contents, which
  // become zeroes as if written.
  if (!hasRights(rights, PagesetRights::kWrite)) {
    return SystemCallError::kAccessDenied;
  }

  // A pager's pages are its to discard, through pagerDiscardPages: a holder of a file's pageset may
  // write to it, but dropping its cached pages behind the file system's back is another matter.
  if (target->pager()) {
    return SystemCallError::kInvalid;
  }

  // An unaligned or out-of-range span, or a fixed pageset, throws, and reaches user mode as an
  // errno through the dispatcher.
  target->discard(offset, size);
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

  // kAlloc, as for pagesetAlloc: adding pages is separate from what may be done to existing ones.
  if (!hasRights(rights, PagesetRights::kAlloc)) {
    return SystemCallError::kAccessDenied;
  }

  // A size smaller than the current one, larger than a page table can describe, or a fixed pageset
  // all throw, and reach user mode as an errno through the dispatcher.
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

  // Adding pages requires kAlloc rather than kWrite: what mappings may do to existing pages and
  // whether new pages may appear are separate, and a holder allowed to fill a pageset may not be
  // allowed to write through it.
  if (!hasRights(rights, PagesetRights::kAlloc)) {
    return SystemCallError::kAccessDenied;
  }

  // An unaligned offset or a range past the end throws, and reaches user mode as an errno through
  // the dispatcher. No user memory is touched: the caller names a pageset offset, not an address,
  // which is the difference from vmarAlloc.
  target->allocate(offset, size);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
