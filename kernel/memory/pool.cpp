/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pool support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace desktop::kernel {

static constexpr size_t kNumPages = 0x40000;
static std::bitset<kNumPages> pageBitmap;
static void *const kPoolBase = reinterpret_cast<void *>(0xfffffe8000000000);
static size_t searchOffset;
static Spinlock poolLock;

void *allocatePool(size_t size, MemoryPermissions permissions) {
  assert((permissions == MemoryPermissions::kRead) ||
         (permissions == MemoryPermissions::kReadWrite));

  void *start = reserveMapping(size);

  size_t highest = 0;
  size_t pages = size / kPageSize;

  try {
    for (; highest < pages; ++highest) {
      mapPage(addPtr(start, highest * kPageSize), allocatePage(false), permissions);
    }
  } catch (OutOfMemoryException &e) {
    for (size_t i = 0; i < highest; ++i) {
      unmapPage(addPtr(start, i * kPageSize), true);
    }

    freeReservation(start, size);
    DbgPrintf("Out of physical memory (%zu pages requested)", pages);
    throw;
  }

  return start;
}

void commitPages(void *start, size_t size, MemoryPermissions permissions) {
  assert(start >= kPoolBase);

  uintptr_t offset =
      (reinterpret_cast<uintptr_t>(start) - reinterpret_cast<uintptr_t>(kPoolBase)) / kPageSize;

  size_t highest = 0;
  size_t pages = pagesInSpan(start, size);

  try {
    for (; highest < pages; ++highest) {
      assert(pageBitmap[offset + highest] != false);
      mapPage(addPtr(start, highest * kPageSize), allocatePage(false), permissions);
    }
  } catch (OutOfMemoryException &e) {
    for (size_t i = 0; i < highest; ++i) {
      assert(pageBitmap[offset + i] != false);
      unmapPage(addPtr(start, i * kPageSize), true);
    }

    DbgPrintf("Out of physical memory (%zu pages requested)", pages);
    throw;
  }
}

void decommitPages(void *address, size_t size) {
  size = alignUp(size, kPageSize);
  assert(address >= kPoolBase);

  uintptr_t offset =
      (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(kPoolBase)) / kPageSize;

  size_t pages = size / kPageSize;

  for (size_t i = 0; i < pages; ++i) {
    assert(pageBitmap[offset + i] != false);
    unmapPage(addPtr(address, i * kPageSize), true);
  }
}

void freePool(void *address, size_t size) {
  decommitPages(address, size);
  freeReservation(address, size);
}

void freeReservation(void *address, size_t size) {
  size = alignUp(size, kPageSize);
  assert(address >= kPoolBase);

  uintptr_t offset =
      (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(kPoolBase)) / kPageSize;

  size_t pages = size / kPageSize;

  Lock::Region lock(poolLock);
  for (size_t i = 0; i < pages; ++i) {
    assert(pageBitmap[offset + i] != false);
    freePte(addPtr(address, i * kPageSize));
    pageBitmap[offset + i] = false;
  }
}

void *mapIoSpace(physaddr_t physical, size_t size, MemoryPermissions permissions,
                 MemoryCache cache) {
  size = pagesInSpan(physical, size) * kPageSize;
  auto offset = pageOffset(physical);
  physical = pageAlign(physical);

  void *address = reserveMapping(size);
  for (size_t i = 0; i < size; i += kPageSize) {
    mapPage(addPtr(address, i), physical + i, permissions, cache);
  }

  return addPtr(address, offset);
}

void *reserveMapping(size_t size) {
  size = alignUp(size, kPageSize);

  Lock::Region lock(poolLock);

  size_t highest = 0;
  size_t num = 0;
  size_t offset = searchOffset;
  size_t pages = size / kPageSize;

  for (size_t i = 0; i < kNumPages; ++i, ++searchOffset) {
    if (searchOffset >= kNumPages) {
      num = 0;
      offset = 0;
      searchOffset = 0;
    }

    if (pageBitmap[searchOffset] != false) {
      num = 0;
      offset = searchOffset + 1;
      continue;
    }

    if (++num == pages) {
      ++searchOffset;
      try {
        for (; highest < pages; ++highest) {
          reservePte(addPtr(kPoolBase, (offset + highest) * kPageSize));
          pageBitmap[offset + highest] = true;
        }
      } catch (OutOfMemoryException &e) {
        for (size_t j = 0; j < highest; ++j) {
          freePte(addPtr(kPoolBase, (offset + j) * kPageSize));
          pageBitmap[offset + j] = false;
        }

        DbgPrintf("Cannot reserve page mapping (%zu pages requested)", pages);
        throw;
      }

      return addPtr(kPoolBase, offset * kPageSize);
    }
  }

  DbgPrintf("Out of address space (%zu pages requested)", pages);
  throw OutOfMemoryException();
}

void unmapIoSpace(void *address, size_t size) {
  assert(address >= kPoolBase);
  size = pagesInSpan(address, size) * kPageSize;
  address = pageAlign(address);

  for (size_t i = 0; i < size; i += kPageSize) {
    unmapPage(addPtr(address, i), false);
  }

  freeReservation(address, size);
}
} // namespace desktop::kernel
