/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Physical memory routines
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace desktop::kernel {

PageList freePageList;
PageList zeroPageList;
static Spinlock pageListLock;
PageDatabaseEntry *pageDatabase;
PageDatabaseEntry *pageDatabaseEnd;

static void zeroPage(physaddr_t physical);

physaddr_t allocatePage(bool zeroed) {
  Lock::Region lock(pageListLock);

  if (zeroed) {
    if (zeroPageList.empty()) {
      if (freePageList.empty()) {
        throw OutOfMemoryException();
      }

      auto &entry = freePageList.front();
      freePageList.pop_front();
      zeroPage(entry.physicalAddress());
      return entry.physicalAddress();
    }

    auto &entry = zeroPageList.front();
    zeroPageList.pop_front();
    return entry.physicalAddress();
  }

  if (freePageList.empty()) {
    if (zeroPageList.empty()) {
      throw OutOfMemoryException();
    }

    auto &entry = zeroPageList.front();
    zeroPageList.pop_front();
    return entry.physicalAddress();
  }

  auto &entry = freePageList.front();
  freePageList.pop_front();
  return entry.physicalAddress();
}

void freePage(physaddr_t address) {
  auto entry = getPageEntry(address);
  if (!entry) {
    throw AccessViolationException();
  }

  entry->type(PageDatabaseEntry::Type::kFree);

  Lock::Region lock(pageListLock);
  freePageList.push_front(*entry);
}

PageDatabaseEntry *getPageEntry(physaddr_t address) {
  auto entry = &pageDatabase[address / kPageSize];
  if (entry < pageDatabaseEnd) {
    return entry;
  } else {
    return nullptr;
  }
}

void zeroPage(physaddr_t physical) {
  HyperspaceMapping mapping(physical, MemoryPermissions::kReadWrite);
  memset(mapping.address(), 0, kPageSize);
}
} // namespace desktop::kernel
