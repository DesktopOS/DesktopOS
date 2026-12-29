/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pageset self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <bit>
#include <cstring>
#include <iterator>
#include <kernel/account.h>
#include <kernel/compress.h>
#include <kernel/device.h>
#include <kernel/guest_blocks.h>
#include <kernel/pageset.h>
#include <kernel/user_tables.h>
#include <kernel/user_walk.h>

#ifdef DBG
namespace desktop::kernel {
namespace {

// An address with no memory on any machine we run on: 16 TB, beyond the page database and within
// both architectures' physical address width, so it is a hole rather than an invalid value.
constexpr physaddr_t kNotMemory = physaddr_t{1} << 44;

uint64_t freePages() {
  uint64_t total = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    total += Regions[i].freePages;
  }

  return total;
}

// Checks a contiguous pageset for what a device needs: pages at the reported address, consecutive,
// and aligned to the pageset's size.
void checkContiguous(size_t size, physaddr_t limit) {
  auto pageset = Pageset::createContiguous(size, limit);
  auto base = pageset->address();
  auto extent = pageset->getSize();

  if (base % extent) {
    panic("A contiguous pageset is not aligned to its own extent");
  }

  if ((limit != kNoAddressLimit) && (base + extent > limit)) {
    panic("A contiguous pageset ignored the address limit it was given");
  }

  if (!pageset->directMapped()) {
    panic("A contiguous pageset says the direct map does not reach it");
  }

  // Check every page, not just the ends: a producePage that lost its index would still get both
  // ends right. Pages are written as well as read, since overlapping another allocation is the
  // failure this catches.
  for (uint64_t offset = 0; offset < extent; offset += kPageSize) {
    auto fault = pageset->fault(offset, false);
    if ((fault.kind != PagesetFault::Kind::kReady) || (fault.physical != base + offset)) {
      panic("A contiguous pageset is not contiguous");
    }

    auto memory = static_cast<uint8_t *>(physicalAddressToVirtual(fault.physical));
    if (*memory) {
      panic("A contiguous pageset handed out a page that was not cleared");
    }

    *memory = 0xd7;
  }
}

// A scattered pageset is one allocation per logical page. The list a driver receives must describe
// the same order faulting sees, and sorting must not lose or duplicate a frame.
//
// With `leastOrder`, each run of that many pages has to be one an IOMMU can map with one entry.
void checkScatter(size_t size, physaddr_t limit, unsigned leastOrder = 0) {
  std::vector<physaddr_t> addresses;
  auto pageset = Pageset::createScatter(size, limit, addresses, leastOrder);
  auto extent = pageset->getSize();
  auto run = bytesInOrder(leastOrder);

  if ((extent < size) || (extent % run) || (addresses.size() != extent / kPageSize) ||
      !pageset->directMapped()) {
    panic("A scattered pageset has the wrong shape");
  }

  for (size_t i = 0; i < addresses.size(); ++i) {
    auto address = addresses[i];
    if ((address % kPageSize) || ((limit != kNoAddressLimit) && (address + kPageSize > limit)) ||
        (i && (address <= addresses[i - 1]))) {
      panic("A scattered pageset returned an invalid physical page list");
    }
    if (address % run != i * kPageSize % run) {
      panic("A scattered pageset's runs are not whole");
    }

    auto fault = pageset->fault(i * kPageSize, false);
    if ((fault.kind != PagesetFault::Kind::kReady) || (fault.physical != address)) {
      // Print both addresses, since which bits differ is the diagnosis: a frame missing its top
      // half means a mask built from a 32-bit type (as this test once found in frameOf), which the
      // message alone does not distinguish from a lost page.
      DbgPrintf("Page %zu of %zu is listed at %012lx and faults to %012lx", i, addresses.size(),
                address, fault.physical);
      panic("A scattered pageset's physical list does not match its logical pages");
    }

    auto memory = static_cast<uint8_t *>(physicalAddressToVirtual(address));
    if (*memory) {
      panic("A scattered pageset handed out a page that was not cleared");
    }
    *memory = 0xd7;
  }

  // A device writes these pages by address, so nothing may take one from its frame.
  if (!pageset->pinned() || pageset->compressible() || pageset->compressSome(addresses.size()) ||
      pageset->takePage(0)) {
    panic("A scattered pageset's pages can be moved");
  }

  auto refused = 0;
  try {
    pageset->discard(0, kPageSize);
  } catch (const std::exception &) {
    ++refused;
  }
  try {
    pageset->setVolatile(true);
  } catch (const std::exception &) {
    ++refused;
  }
  try {
    pageset->resize(extent + kPageSize);
  } catch (const std::exception &) {
    ++refused;
  }

  if (refused != 3) {
    panic("A scattered pageset was discarded, offered or resized");
  }

  for (size_t i = 0; i < addresses.size(); ++i) {
    auto fault = pageset->fault(i * kPageSize, false);
    if ((fault.kind != PagesetFault::Kind::kReady) || (fault.physical != addresses[i])) {
      panic("A scattered pageset's page moved");
    }
  }
}

// Checks that a device keeps the memory it was given until it lets go of it, whoever else drops
// theirs, and that its ports are bounded by its description.
void checkDevice() {
  DeviceDescription description{};
  description.requester = kNoRequester;
  description.portCount = 2;
  description.ports[0] = {0x60, 1};
  description.ports[1] = {0x64, 1};

  auto device = Device::create(description);
  if (!device->decodes(0x60, 1) || !device->decodes(0x64, 1) || device->decodes(0x60, 5) ||
      device->decodes(0x61, 1) || device->decodes(0x5f, 2)) {
    panic("A device decodes ports it was not described with");
  }

  // Made before counting, so the kernel heap growing for them cannot look like a leak.
  auto stranger = Pageset::createAnonymous(kPageSize);
  std::vector<uint64_t> addresses;
  addresses.reserve(4);

  auto before = freePages();

  auto contiguous = device->allocate(size_t{2} * kPageSize, kNoAddressLimit, true, addresses);
  if ((addresses.size() != 1) || (addresses[0] != contiguous->address())) {
    panic("A device's contiguous memory reported the wrong address");
  }

  auto scattered = device->allocate(size_t{3} * kPageSize, kNoAddressLimit, false, addresses);
  if ((addresses.size() != 3) || !scattered->pinned()) {
    panic("A device's scattered memory has the wrong shape");
  }

  // Dropping every other reference must not free what the device still holds.
  Pageset *kept = scattered.get();
  contiguous = nullptr;
  scattered = nullptr;
  if (freePages() + 5 > before) {
    panic("A device's memory was freed while the device held it");
  }

  // Unmapping lets the scattered pages go, and unmapping again is refused.
  if (!device->unmap(*kept)) {
    panic("A device did not unmap memory it allocated");
  }

  if (device->unmap(*stranger)) {
    panic("A device unmapped memory it did not allocate");
  }

  // Destroying the device releases the rest.
  device = nullptr;
  if (freePages() != before) {
    panic("A device's memory was not freed with the device");
  }

  auto rejected = false;
  description.ports[1] = {0xffff, 2};
  try {
    Device::create(description);
  } catch (const std::exception &) {
    rejected = true;
  }

  if (!rejected) {
    panic("A device was described with ports past the I/O space");
  }
}

// Checks that a pageset's account follows its pages: produced, compressed, restored, discarded and
// destroyed, that a closed account leaves the pageset unattributed until another adopts it, and
// that a charge passed on returns to its lender. The slot table's pages follow them as kernel
// memory.
//
// Run before any process exists, so nothing else changes the unattributed count meanwhile. Mapped
// pagesets moving to a surviving mapper are left to the test suite, which has address spaces.
void checkCharges() {
  auto account = MemoryAccount::create();
  auto pageset = Pageset::createAnonymous(size_t{4} * kPageSize);
  if (!pageset->charge(*account) || pageset->charge(*account)) {
    panic("An unattributed pageset was not charged exactly once");
  }

  pageset->allocate(0, size_t{4} * kPageSize);
  for (size_t index = 0; index < 3; ++index) {
    pageset->fault(index * kPageSize, true);
  }

  if (account->pagesetPages() != 3) {
    panic("A pageset's produced pages were not charged to its account");
  }

  // Four of a leaf's 512 slots claimed, so the claim needed that leaf and nothing else.
  if ((pageset->tablePages() != 1) || (account->kernelBytes() != kPageSize)) {
    panic("A pageset's slot table was not charged to its account");
  }

  // Compression may decline a page, so only a page it took is checked. Either way the page is still
  // charged, as a frame or as a compressed page.
  if (pageset->compressSome(1)) {
    if ((account->pagesetPages() != 2) || (account->pagesetCompressedPages() != 1)) {
      panic("A compressed pageset page was not charged as compressed");
    }

    // Expanding it back is a frame again.
    pageset->fault(0, true);
  }

  if ((account->pagesetPages() != 3) || account->pagesetCompressedPages() ||
      account->pagesetCompressedBytes()) {
    panic("A restored pageset page was not charged as a frame");
  }

  pageset->discard(0, kPageSize);
  if (account->pagesetPages() != 2) {
    panic("A discarded pageset page stayed charged");
  }

  auto unattributed = unattributedPagesetPages();
  account->close();
  if (account->pagesetPages() || account->kernelBytes() ||
      (unattributedPagesetPages() != unattributed + 2)) {
    panic("A closed account with nothing mapping its pageset did not leave it unattributed");
  }

  if (pageset->charge(*account)) {
    panic("A closed account accepted a charge");
  }

  auto adopter = MemoryAccount::create();
  if (!pageset->charge(*adopter) || (adopter->pagesetPages() != 2) ||
      (adopter->kernelBytes() != kPageSize) || (unattributedPagesetPages() != unattributed)) {
    panic("An unattributed pageset was not adopted with its pages");
  }

  pageset = nullptr;
  if (adopter->pagesetPages() || adopter->kernelBytes()) {
    panic("A destroyed pageset left its pages charged");
  }

  // A charge passed on with transfer, as a service passes a client's memory to it, comes back when
  // the payer closes with nothing mapping the pageset; with the account that passed it closed too,
  // it is nobody's.
  auto lender = MemoryAccount::create();
  auto borrower = MemoryAccount::create();
  auto passed = Pageset::createAnonymous(kPageSize);
  passed->charge(*lender);
  passed->allocate(0, kPageSize);
  passed->fault(0, true);
  if ((passed->transfer(*lender, *borrower) != Pageset::TransferResult::kMoved) ||
      lender->pagesetPages() || (borrower->pagesetPages() != 1)) {
    panic("A pageset's charge was not passed on");
  }

  borrower->close();
  if ((lender->pagesetPages() != 1) || borrower->pagesetPages()) {
    panic("A charge passed on did not return to its lender when the payer closed");
  }

  auto later = MemoryAccount::create();
  passed->transfer(*lender, *later);
  lender->close();
  later->close();
  if (later->pagesetPages() || (unattributedPagesetPages() != unattributed + 1)) {
    panic("A charge whose lender had closed did not become unattributed");
  }

  passed = nullptr;
  if (unattributedPagesetPages() != unattributed) {
    panic("A destroyed unattributed pageset left its pages counted");
  }

  // The other kinds the kernel allocates for: a contiguous block is charged whole from creation,
  // and a physical pageset not at all.
  auto contiguous = Pageset::createContiguous(size_t{2} * kPageSize, kNoAddressLimit);
  if (!contiguous->charge(*adopter) || (adopter->pagesetPages() != 2)) {
    panic("A contiguous pageset's block was not charged");
  }

  contiguous = nullptr;
  auto page = allocatePage(false);
  if (Pageset::createPhysical(page, kPageSize)->charge(*adopter) || adopter->pagesetPages()) {
    panic("A physical pageset was charged for memory it does not own");
  }
  freePage(page);
}
// Checks that a pageset far larger than memory costs only what it holds: claiming all of it, the
// page it holds, and the sweeps and discards that walk it.
void checkLarge() {
  constexpr size_t kSize = size_t{1} << 46;
  auto account = MemoryAccount::create();
  auto pageset = Pageset::createAnonymous(kSize);
  pageset->charge(*account);

  // Claiming every page changes whole spans. The root covers more than the pageset, and the slots
  // past its end stay unclaimed, so at most the path to the last page is needed.
  pageset->allocate(0, kSize);
  auto claimed = pageset->tablePages();
  if ((claimed > SlotTable::kMaxHeight) || (account->kernelBytes() != claimed * kPageSize)) {
    panic("Claiming every page of a large pageset built more than a path to its end");
  }

  // One page at the far end needs at most a node per level more.
  auto far = kSize - kPageSize;
  auto page = pageset->fault(far, true);
  auto nodes = pageset->tablePages();
  if ((page.kind != PagesetFault::Kind::kReady) || (account->pagesetPages() != 1) ||
      (nodes <= claimed) || (nodes > claimed + SlotTable::kMaxHeight) ||
      (account->kernelBytes() != nodes * kPageSize)) {
    panic("A page at the end of a large pageset was not held as a page and a path to it");
  }

  // Neither sweep may walk 2^34 slots to find it. Compression may decline the page; either way it
  // is still held, and discarding it below lets go of what it became.
  pageset->compressSome(1);

  // Discarding everything empties the leaf, and each node above it in turn.
  pageset->discard(0, kSize);
  if ((pageset->tablePages() != claimed) || (account->kernelBytes() != claimed * kPageSize) ||
      account->pagesetPages()) {
    panic("Discarding a large pageset's only page left its slot table behind");
  }

  // A claim ending partway through a leaf needs that leaf, and claiming the rest frees it again.
  auto partial = Pageset::createAnonymous(kSize);
  partial->allocate(kPageSize, size_t{3} * kPageSize);
  if (!partial->tablePages() || (partial->fault(0, false).kind != PagesetFault::Kind::kAbsent) ||
      (partial->fault(kPageSize, false).kind != PagesetFault::Kind::kReady)) {
    panic("Part of a large pageset was not claimed as asked");
  }

  partial->discard(kPageSize, kPageSize);
  partial->allocate(0, kSize);
  if (partial->tablePages() != claimed) {
    panic("Claiming the rest of a partly claimed pageset kept its slot table");
  }

  // Growing within what the table already covers changes nothing in it: the pages past the old end
  // were unclaimed all along.
  partial->resize(size_t{2} * kSize);
  if ((partial->tablePages() != claimed) ||
      (partial->fault(kSize, false).kind != PagesetFault::Kind::kAbsent) ||
      (partial->fault(kSize - kPageSize, false).kind != PagesetFault::Kind::kReady)) {
    panic("Growing a large pageset changed what it held");
  }
}

// Checks that presence reports the pages holding anything, a frame or a compressed block, and none
// that were claimed and never touched, or discarded.
void checkPresence() {
  constexpr size_t kPages = 200;
  auto account = MemoryAccount::create();
  auto pageset = Pageset::createAnonymous(kPages * kPageSize);
  pageset->charge(*account);
  pageset->allocate(0, kPages * kPageSize);
  for (size_t page : {size_t{1}, size_t{63}, size_t{64}, size_t{130}, size_t{199}}) {
    auto fault = pageset->fault(page * kPageSize, true);
    if (fault.kind != PagesetFault::Kind::kReady) {
      panic("A page of an anonymous pageset could not be had");
    }
    // Something other than zeroes, so that compression keeps it.
    memset(physicalAddressToVirtual(fault.physical), static_cast<int>(page), 64);
  }
  pageset->discard(130 * kPageSize, kPageSize);
  pageset->compressSome(1);

  uint64_t bits[(kPages + 63) / 64];
  pageset->presence(0, kPages * kPageSize, bits);
  const uint64_t expected[] = {(uint64_t{1} << 1) | (uint64_t{1} << 63), 1, 0, uint64_t{1} << 7};
  static_assert(std::size(expected) == std::size(bits));
  if (memcmp(bits, expected, sizeof(bits)) != 0) {
    panic("Presence reported pages other than those that hold anything");
  }

  // From an offset, counting from it.
  pageset->presence(63 * kPageSize, 2 * kPageSize, bits);
  if (bits[0] != 3) {
    panic("Presence from an offset reported other pages");
  }
}

// Checks that no pageset is shown as part of a program's image and mapped writable at once, across
// reservations and within one, and that a reservation letting go of one kind of mapping lets the
// other in. The suite checks the same through vmarMap and the C library.
void checkImages() {
  auto pageset = Pageset::createAnonymous(kPageSize);
  PagesetMapping writer;
  writer.pageset = pageset;
  PagesetMapping image;
  image.pageset = pageset;

  if (!pageset->attachMapping(writer, false, true)) {
    panic("A writable mapping of a pageset nothing else maps was refused");
  }
  if (pageset->attachMapping(image, true, false) || image.PagesetMappingHook::is_linked()) {
    panic("An image mapping of a pageset mapped writable was allowed");
  }
  if (pageset->markMapping(writer, true, true)) {
    panic("One reservation was allowed to show a pageset as an image and map it writable");
  }
  if (!pageset->markMapping(writer, false, false) || !pageset->attachMapping(image, true, false)) {
    panic("An image mapping was refused once the writable mapping went");
  }
  if (pageset->markMapping(writer, false, true)) {
    panic("A writable mapping of a pageset shown as an image was allowed");
  }
  if (!pageset->markMapping(writer, true, false)) {
    panic("A second image mapping of a pageset was refused");
  }

  pageset->detachMapping(image);
  pageset->detachMapping(writer);
  if (!pageset->attachMapping(image, false, true)) {
    panic("A writable mapping was refused once every image mapping went");
  }
}

// Checks that a pageset produces a block whole, once, where nothing in it has been touched, and
// that one page going ends it as a block until all of it has gone.
void checkBlocks() {
  constexpr size_t kBlock = kMediumPageSize;
  auto account = MemoryAccount::create();
  auto pageset = Pageset::createAnonymous(2 * kBlock + kPageSize);
  pageset->charge(*account);
  pageset->allocate(0, pageset->getSize());
  if (pageset->wantsBlock(0)) {
    panic("A pageset no guest maps would produce a block");
  }

  pageset->preferBlocks();
  if (!pageset->wantsBlock(kBlock + kPageSize) || pageset->wantsBlock(2 * kBlock)) {
    panic("A pageset does not want exactly the blocks inside it");
  }

  // Mapping ahead leaves an untouched block alone.
  if (pageset->faultAhead(0).kind != PagesetFault::Kind::kAbsent) {
    panic("A page of an untouched block was produced ahead of the block");
  }

  pageset->produceBlock(kBlock + kPageSize);
  auto base = pageset->block(kBlock);
  if (!base || pageset->block(0) || pageset->wantsBlock(kBlock) ||
      (account->pagesetPages() != kBlockPages)) {
    panic("A block was not produced, or was counted wrong");
  }
  if (pageset->fault(2 * kBlock - kPageSize, true).physical != base + kBlock - kPageSize) {
    panic("A block's last page is not where the block ends");
  }

  // Again does nothing, and neither does a block something in has been touched.
  pageset->produceBlock(kBlock);
  pageset->fault(kPageSize, true);
  pageset->produceBlock(0);
  if ((pageset->block(kBlock) != base) || pageset->wantsBlock(0) || pageset->block(0) ||
      (account->pagesetPages() != kBlockPages + 1)) {
    panic("A block was produced over pages already there");
  }

  pageset->discard(kBlock + kPageSize, kPageSize);
  if (pageset->block(kBlock) || pageset->wantsBlock(kBlock)) {
    panic("A block missing a page is still one");
  }
  pageset->fault(kBlock + kPageSize, true);
  pageset->discard(kBlock, kBlock);
  if (!pageset->wantsBlock(kBlock) || (account->pagesetPages() != 1)) {
    panic("A discarded block is not one to produce again");
  }

  pageset = nullptr;
  account->close();
}

// Checks a guest's tables with a block among pages: what finds it, and what takes it away.
void checkBlockEntries() {
  constexpr size_t kBlock = kMediumPageSize;
  UserTables tables(createGuestTables(), false, true);
  auto physical = allocateSplitPages(std::countr_zero(kBlockPages), false);
  if (!physical) {
    panic("There is no 2 MB block at boot");
  }

  auto map = [&] {
    return mapGuestBlock(tables, kBlock, physical, MemoryPermissions::kReadWrite,
                         MemoryCache::kWriteBack);
  };
  auto page = [](uintptr_t address) { return reinterpret_cast<void *>(address); };

  // A page on each side, the first in the block's own table at level 2.
  mapUserPage(tables, page(kBlock - kPageSize), physical, MemoryPermissions::kRead,
              MemoryCache::kWriteBack);
  if (map().pages != kBlockPages) {
    panic("A block was not counted as its pages");
  }

  if (!findGuestBlock(tables, 2 * kBlock - 1) || findGuestBlock(tables, kBlock - 1) ||
      findGuestBlock(tables, 2 * kBlock) || findUserPte(tables.root, page(kBlock)) ||
      (nextUserPage(tables.root, kBlock, 2 * kBlock) != 2 * kBlock)) {
    panic("A guest's block is not found where it is, or is taken for a table");
  }

  // Only a frame it maps, at the address it maps it.
  physaddr_t frames[] = {0, physical + kPageSize, physical + 3 * kPageSize};
  if (dropGuestBlocksIf(tables, kBlock, frames, 2).pages != kBlockPages) {
    panic("A block did not go with one of its frames");
  }
  map();
  if (dropGuestBlocksIf(tables, kBlock, frames, 1).pages ||
      dropGuestBlocksIf(tables, kBlock + kPageSize, frames + 2, 1).pages) {
    panic("A block went with a frame it does not map there");
  }

  // Part of a block takes it all, across tables missing on the way.
  if (dropGuestBlocks(tables, 2 * kBlock, kUserAddressLimit - 2 * kBlock).pages ||
      (dropGuestBlocks(tables, 2 * kBlock - kPageSize, levelSpan(4)).pages != kBlockPages) ||
      findGuestBlock(tables, kBlock)) {
    panic("A range did not take exactly the blocks in it");
  }

  // Pages give way to a block.
  mapUserPage(tables, page(kBlock + kPageSize), physical, MemoryPermissions::kRead,
              MemoryCache::kWriteBack);
  auto released = unmapBlockPages(tables, kBlock);
  if ((released.pages != 1) || (released.tables != 1) || unmapBlockPages(tables, kBlock).tables) {
    panic("A block's pages did not make way for it");
  }
  map();

  // Emptied as a guest's destruction does, after which only tables are left to free.
  dropGuestBlocks(tables, 0, kUserAddressLimit);
  unmapUserPages(tables, nullptr, 2 * kBlock);
  destroyUserAddressSpace(tables.root);
  for (size_t i = 0; i < kBlockPages; ++i) {
    freePage(physical + i * kPageSize);
  }
}
} // namespace

// Checks what user mode cannot reach.
//
// Device memory needs a device handle, which only the Device Manager can create, and ordinary
// programs cannot create pagesets over non-RAM memory, so apps/testsuite can test neither the
// allocation below nor directMapped for a device aperture; the test service allocates through a
// device it describes. The suite does check the other side: that a mapping requesting a cache
// attribute over direct-mapped pages, or a view of them, is refused.
void pagesetSelfTest() {
  // Warm up before counting: the first pageset, or list of addresses of its length, can grow the
  // kernel's pool or heap by a page that is never returned, which is correct behavior but would
  // look like a leak in a free page count.
  checkContiguous(kPageSize, kNoAddressLimit);
  checkScatter(kPageSize, kNoAddressLimit);
  checkScatter(kPageSize, kNoAddressLimit, 2);
  checkScatter(size_t{5} * kPageSize + 1, kNoAddressLimit, 2);

  auto before = freePages();

  // One page, a size that rounds up to a larger block, and the largest block the allocator
  // provides.
  checkContiguous(kPageSize, kNoAddressLimit);
  checkContiguous(size_t{5} * kPageSize, kNoAddressLimit);
  checkContiguous(bytesInOrder(kMaxAllocationOrder), kNoAddressLimit);
  checkScatter(size_t{5} * kPageSize + 1, kNoAddressLimit);

  // Runs of 16 KB, as an Apple silicon Mac's IOMMUs map.
  checkScatter(kPageSize, kNoAddressLimit, 2);
  checkScatter(size_t{5} * kPageSize + 1, kNoAddressLimit, 2);

  // As many pages as a 4K window's GPU buffer, whose sort once overflowed a kernel stack.
  checkScatter(size_t{32} << 20, kNoAddressLimit);

  // On the heap at boot, which has 2 MB blocks to spare, a scattered pageset takes its pages in
  // them, so a GPU can map it in 2 MB pages.
  {
    constexpr size_t kLarge = size_t{2} << 20;
    std::vector<physaddr_t> addresses;
    auto pageset = Pageset::createScatter(2 * kLarge, kNoAddressLimit, addresses);

    // The addresses ascend without repeating, so a run's ends are enough to show it is unbroken.
    auto pages = kLarge / kPageSize;
    auto large = false;
    for (size_t i = 0; i + pages <= addresses.size(); ++i) {
      large |= !(addresses[i] % kLarge) &&
               (addresses[i + pages - 1] == addresses[i] + kLarge - kPageSize);
    }

    if (!large) {
      panic("A scattered pageset took no 2 MB block from a heap that had them");
    }
  }

  // Below 4 GB, where the regions are split so the limit is exact, on a machine with memory there.
  constexpr auto kFourGigabytes = physaddr_t{1} << 32;
  if (Regions[0].base < kFourGigabytes) {
    checkContiguous(size_t{2} * kPageSize, kFourGigabytes);
    checkScatter(size_t{3} * kPageSize, kFourGigabytes);
  }

  // All of those were destroyed with their last reference, so the allocator should have everything
  // back, proving the destructor frees the whole block and not one page.
  if (freePages() != before) {
    panic("A device pageset did not give its pages back");
  }

  checkCharges();
  checkLarge();
  checkPresence();
  checkDevice();
  checkImages();
  checkBlocks();
  checkBlockEntries();

  // A request larger than the allocator's largest block must be refused, not panic inside the
  // allocator.
  auto refused = false;
  try {
    Pageset::createContiguous(bytesInOrder(kMaxAllocationOrder) + kPageSize, kNoAddressLimit);
  } catch (const std::exception &) {
    refused = true;
  }

  if (!refused) {
    panic("A contiguous pageset larger than one block was not refused");
  }

  // The distinction the mapping rules depend on: anonymous pagesets are RAM, physical pagesets over
  // RAM are RAM, and only a pageset over an address the page database does not cover may be mapped
  // with a cache attribute.
  if (!Pageset::createAnonymous(kPageSize)->directMapped()) {
    panic("An anonymous pageset says the direct map does not reach it");
  }

  // An allocator page, which is RAM. Freed after the pageset, since a physical pageset does not own
  // what it describes.
  auto page = allocatePage(false);
  auto reachable = Pageset::createPhysical(page, kPageSize)->directMapped();
  freePage(page);

  if (!reachable) {
    panic("A physical pageset over RAM says the direct map does not reach it");
  }

  if (Pageset::createPhysical(kNotMemory, kPageSize)->directMapped()) {
    panic("A physical pageset over a hole says the direct map reaches it");
  }

  // What pagesetCreatePhysical refuses: memory the allocator hands out, freed or not, and what the
  // kernel reserved for itself at boot, such as its own code; but neither a hole nor RAM published
  // as a device.
  auto allocated = allocatePage(false);
  auto counted = containsKernelMemory(allocated, kPageSize);
  freePage(allocated);
  if (!counted || !containsKernelMemory(allocated, kPageSize)) {
    panic("An allocator page was not counted as kernel memory");
  }

  if (!containsKernelMemory(boot::virtualAddressToPhysical(&pagesetSelfTest), kPageSize)) {
    panic("The kernel's own code was not counted as kernel memory");
  }

  // A range reaching from a hole into the allocator page counts, as does one that wraps.
  if (containsKernelMemory(kNotMemory, kPageSize) ||
      (!isPhysicalMemory(allocated - kPageSize) &&
       !containsKernelMemory(allocated - kPageSize, 2 * kPageSize)) ||
      !containsKernelMemory(~physaddr_t{0} - kPageSize, 2 * kPageSize)) {
    panic("A range's kernel memory was misjudged");
  }

  // A device page exists only where the loader placed a RAM disk (tools/run.py --ram-disk).
  for (size_t i = 0; i < RegionCount; ++i) {
    const auto &region = Regions[i];
    for (uint32_t page = 0; page < region.pages; ++page) {
      if ((region.info[page].state == PageState::kDevice) &&
          containsKernelMemory(region.base + uint64_t{page} * kPageSize, kPageSize)) {
        panic("A RAM disk's page was counted as kernel memory");
      }
    }
  }

  auto view = Pageset::createPhysicalView(kNotMemory, kPageSize, MemoryCache::kWriteCombining);
  if (!view->allowsCache(MemoryCache::kWriteCombining) ||
      view->allowsCache(MemoryCache::kWriteBack)) {
    panic("A physical view did not retain its cache mode");
  }
  // A view taken from a pageset rather than an address: bounded by it, and no wider in cache modes.
  auto window = Pageset::createPhysical(kNotMemory, size_t{4} * kPageSize);
  auto part =
      Pageset::createView(*window, size_t{2} * kPageSize, kPageSize, MemoryCache::kWriteCombining);
  auto partFault = part->fault(0, false);
  if ((partFault.kind != PagesetFault::Kind::kReady) ||
      (partFault.physical != kNotMemory + size_t{2} * kPageSize) ||
      part->allowsCache(MemoryCache::kWriteBack)) {
    panic("A view of a physical pageset shows the wrong memory");
  }

  auto refusals = 0;
  auto refuse = [&](auto &&make) {
    try {
      make();
    } catch (const std::exception &) {
      ++refusals;
    }
  };
  refuse([&] {
    Pageset::createView(*window, size_t{3} * kPageSize, size_t{2} * kPageSize,
                        MemoryCache::kWriteBack);
  });
  refuse([&] { Pageset::createView(*window, kPageSize / 2, kPageSize, MemoryCache::kWriteBack); });
  refuse([&] { Pageset::createView(*part, 0, kPageSize, MemoryCache::kWriteBack); });
  refuse([&] {
    Pageset::createView(*Pageset::createAnonymous(kPageSize), 0, kPageSize,
                        MemoryCache::kWriteBack);
  });
  refuse([&] {
    Pageset::createView(*Pageset::createContiguous(kPageSize, kNoAddressLimit), 0, kPageSize,
                        MemoryCache::kWriteBack);
  });
  if (refusals != 5) {
    panic("A view was made past its source, at an unaligned offset, in a cache mode its source "
          "refuses, or of memory the kernel allocated");
  }

  view->revokeAll();
  auto fault = view->fault(0, false);
  if ((fault.kind != PagesetFault::Kind::kFailed) || (fault.error != SystemCallError::kCanceled)) {
    panic("A revoked physical view remained accessible");
  }

  refuse([&] { Pageset::createView(*view, 0, kPageSize, MemoryCache::kWriteCombining); });
  if (refusals != 6) {
    panic("A view was made of a revoked pageset");
  }

  // Revoking a pageset revokes the views made of it, so a process lent one cannot make a view of
  // its own that keeps the memory past the lender's revoke. Its source and its siblings are left
  // alone.
  auto lent = Pageset::createView(*window, 0, size_t{2} * kPageSize, MemoryCache::kWriteCombining);
  auto kept = Pageset::createView(*lent, kPageSize, kPageSize, MemoryCache::kWriteCombining);
  lent->revokeAll();
  auto keptFault = kept->fault(0, false);
  if (!kept->revoked() || (keptFault.kind != PagesetFault::Kind::kFailed) ||
      (keptFault.error != SystemCallError::kCanceled) || window->revoked() || part->revoked()) {
    panic("A revoke missed a view made of the pageset, or reached past it");
  }

  // Views nest only so deep, since each holds its source and releasing a chain runs one destructor
  // inside another. Revoking the first pageset still reaches the deepest.
  auto nested = window;
  for (unsigned depth = 0; depth < kPagesetViewDepth; ++depth) {
    nested = Pageset::createView(*nested, 0, kPageSize, MemoryCache::kWriteCombining);
  }
  refuse([&] { Pageset::createView(*nested, 0, kPageSize, MemoryCache::kWriteCombining); });
  if (refusals != 7) {
    panic("A view was made deeper than kPagesetViewDepth");
  }

  window->revokeAll();
  if (!nested->revoked() || !part->revoked()) {
    panic("A revoke missed a view of a view");
  }
}
} // namespace desktop::kernel
#endif
