#include <common/kprintf.h>
#include <common/ptr.h>
#include <mm/boot.h>
#include <mm/page_db.h>
#include <mm/types.h>
#include <string.h>

#include <new>

#include "buddy.h"

namespace desktop::kernel::mm {

namespace {

extern "C" const void *__kernel_image_start;
extern "C" const void *__kernel_image_end;

class Entry;
Entry *pageDatabase;
Entry *pageDatabaseEnd;
physaddr_t ramStart = -1;
physaddr_t ramEnd;

class Entry {
public:
  enum class Type { Reserved, Free, InUse };

  Entry(Type type) : type_(type) {}
  physaddr_t physicalAddress() { return (this - pageDatabase) * kPageSize; }
  Type type() { return type_; }
  void type(Type type) { type_ = type; }

private:
  Type type_;
};

Entry *getEntry(physaddr_t address) {
  auto entry = &pageDatabase[address / kPageSize];
  if (entry < pageDatabaseEnd) {
    return entry;
  } else {
    return nullptr;
  }
}

void markRangeInUse(physaddr_t lowest, physaddr_t highest) {
  // Ensure that the entirety of the pages involved are marked, even if the specified range
  // contains partial pages.
  const auto start = alignDown(lowest, kPageSize);
  const auto end = alignUp(highest, kPageSize);

  kprintf("Marking 0x%llx-0x%llx in-use", start, end);

  for (auto i = start; i < end; i += kPageSize) {
    auto entry = getEntry(i);

    // The page must exist in the memory map.
    if (!entry) {
      kprintf("The memory map provided by the boot loader is invalid");
    } else {
      entry->type(Entry::Type::InUse);
    }
  }
}
} // namespace

namespace boot {

void pageDbInit(physaddr_t highest) {
  ramEnd = highest;

  // Calculate the size needed for the page database based on the highest available memory
  // address, and start the database at that distance from the top of the available range.
  auto start = highest - highest / kPageSize * sizeof(Entry);
  pageDatabase = reinterpret_cast<Entry *>(physicalAddressToVirtual(start));

  // pageDatabaseEnd is one byte beyond the last entry.
  const auto end = highest;
  pageDatabaseEnd = reinterpret_cast<Entry *>(physicalAddressToVirtual(end));

  kprintf("Page database %p-%p", pageDatabase, pageDatabaseEnd);

  // Initialize buddy allocator and account for the space it uses.
  start -= BuddyAllocator::init(highest, pageDatabase);

  // Initialize each page as reserved, except for the zero page, page database, and buddy allocator,
  // which are in use. Some of the reserved pages will be converted to other types later.
  for (auto entry = pageDatabase; entry < pageDatabaseEnd; ++entry) {
    auto type = Entry::Type::Reserved;
    const auto physaddr = entry->physicalAddress();
    if ((physaddr == 0) || ((physaddr >= start) && (physaddr < end)) ||
        ((physaddr >= kernelImageVaToPhysical(&__kernel_image_start)) &&
         (physaddr < kernelImageVaToPhysical(&__kernel_image_end)))) {
      type = Entry::Type::InUse;
    }

    // Initialize page database entry.
    new (entry) Entry(type);
  }
}

void markRangeFree(physaddr_t lowest, physaddr_t highest) {
  ramEnd = lowest < ramEnd ? lowest : ramEnd;

  // Do not mark partial pages as available, in case part of the page is reserved for some other
  // use.
  const auto start = alignUp(lowest, kPageSize);
  const auto end = alignDown(highest, kPageSize);

  kprintf("Marking 0x%llx-0x%llx free", start, end);

  for (auto i = start; i < end; i += kPageSize) {
    auto entry = getEntry(i);

    // The page must exist in the memory map.
    if (!entry) {
      kprintf("The memory map provided by the boot loader is invalid");
    } else if (entry->type() == Entry::Type::InUse) {
      // The page may have already been marked as in-use.
      continue;
    }

    entry->type(Entry::Type::Free);
    BuddyAllocator::deallocate(i, kPageSize);
  }
}
} // namespace boot

physaddr_t PageDb::allocate(size_t size, bool zeroed) {
  assert(size >= kPageSize);
  assert(isPowerOf2(size));

  auto physaddr = BuddyAllocator::allocate(size);
  if (physaddr == 0) {
    kprintf("Out of physical memory");
    return 0;
  }

  for (auto i = physaddr; i < physaddr + size; i += kPageSize) {
    auto entry = getEntry(i);
    assert(entry->type() == Entry::Type::Free);
    entry->type(Entry::Type::InUse);
  }

  if (zeroed) {
    void *mem = physicalAddressToVirtual(physaddr);
    memset(mem, 0, size);
  }

  return physaddr;
}

void PageDb::free(physaddr_t address, size_t size) {
  assert(isPageAligned(address));
  assert(size >= kPageSize);
  assert(isPowerOf2(size));

  for (auto i = address; i < address + size; i += kPageSize) {
    auto entry = getEntry(i);
    assert(entry->type() == Entry::Type::InUse);
    entry->type(Entry::Type::Free);
  }

  BuddyAllocator::deallocate(address, size);
}

std::pair<physaddr_t, physaddr_t> PageDb::getRegion() { return {ramStart, ramEnd}; }

} // namespace desktop::kernel::mm