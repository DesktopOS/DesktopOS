/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pool support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace desktop::kernel {

static constexpr size_t numPages = 0x40000;
static std::bitset<numPages> pageBitmap;
static void *const poolBase = reinterpret_cast<void *>(0xfffffe8000000000);
static size_t searchOffset;
static Spinlock poolLock;

void *allocatePool(size_t size, MemoryPermissions permissions) {
  assert((permissions == MemoryPermissions::Read) || (permissions == MemoryPermissions::ReadWrite));

  void *start = reserveMapping(size);

  size_t highest = 0;
  size_t pages = size / PageSize;

  try {
    for (; highest < pages; ++highest) {
      mapPage(addPtr(start, highest * PageSize), allocatePage(false), permissions);
    }
  } catch (OutOfMemoryException &e) {
    for (size_t i = 0; i < highest; ++i) {
      unmapPage(addPtr(start, i * PageSize), true);
    }

    freeReservation(start, size);
    DbgPrintf("Out of physical memory (%zu pages requested)", pages);
    throw;
  }

  return start;
}

void commitPages(void *start, size_t size, MemoryPermissions permissions) {
  assert(start >= poolBase);

  uintptr_t offset =
      (reinterpret_cast<uintptr_t>(start) - reinterpret_cast<uintptr_t>(poolBase)) / PageSize;

  size_t highest = 0;
  size_t pages = pagesInSpan(start, size);

  try {
    for (; highest < pages; ++highest) {
      assert(pageBitmap[offset + highest] != false);
      mapPage(addPtr(start, highest * PageSize), allocatePage(false), permissions);
    }
  } catch (OutOfMemoryException &e) {
    for (size_t i = 0; i < highest; ++i) {
      assert(pageBitmap[offset + i] != false);
      unmapPage(addPtr(start, i * PageSize), true);
    }

    DbgPrintf("Out of physical memory (%zu pages requested)", pages);
    throw;
  }
}

void decommitPages(void *address, size_t size) {
  size = alignUp(size, PageSize);
  assert(address >= poolBase);

  uintptr_t offset =
      (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(poolBase)) / PageSize;

  size_t pages = size / PageSize;

  for (size_t i = 0; i < pages; ++i) {
    assert(pageBitmap[offset + i] != false);
    unmapPage(addPtr(address, i * PageSize), true);
  }
}

void freePool(void *address, size_t size) {
  decommitPages(address, size);
  freeReservation(address, size);
}

void freeReservation(void *address, size_t size) {
  size = alignUp(size, PageSize);
  assert(address >= poolBase);

  uintptr_t offset =
      (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(poolBase)) / PageSize;

  size_t pages = size / PageSize;

  Lock::Region lock(poolLock);
  for (size_t i = 0; i < pages; ++i) {
    assert(pageBitmap[offset + i] != false);
    freePte(addPtr(address, i * PageSize));
    pageBitmap[offset + i] = false;
  }
}

void *mapIoSpace(physaddr_t physical, size_t size, MemoryPermissions permissions,
                 MemoryCache cache) {
  size = pagesInSpan(physical, size) * PageSize;
  auto offset = pageOffset(physical);
  physical = pageAlign(physical);

  void *address = reserveMapping(size);
  for (size_t i = 0; i < size; i += PageSize) {
    mapPage(addPtr(address, i), physical + i, permissions, cache);
  }

  return addPtr(address, offset);
}

void *reserveMapping(size_t size) {
  size = alignUp(size, PageSize);

  Lock::Region lock(poolLock);

  size_t highest = 0;
  size_t num = 0;
  size_t offset = searchOffset;
  size_t pages = size / PageSize;

  for (size_t i = 0; i < numPages; ++i, ++searchOffset) {
    if (searchOffset >= numPages) {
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
          reservePte(addPtr(poolBase, (offset + highest) * PageSize));
          pageBitmap[offset + highest] = true;
        }
      } catch (OutOfMemoryException &e) {
        for (size_t j = 0; j < highest; ++j) {
          freePte(addPtr(poolBase, (offset + j) * PageSize));
          pageBitmap[offset + j] = false;
        }

        DbgPrintf("Cannot reserve page mapping (%zu pages requested)", pages);
        throw;
      }

      return addPtr(poolBase, offset * PageSize);
    }
  }

  DbgPrintf("Out of address space (%zu pages requested)", pages);
  throw OutOfMemoryException();
}

void unmapIoSpace(void *address, size_t size) {
  assert(address >= poolBase);
  size = pagesInSpan(address, size) * PageSize;
  address = pageAlign(address);

  for (size_t i = 0; i < size; i += PageSize) {
    unmapPage(addPtr(address, i), false);
  }

  freeReservation(address, size);
}
} // namespace desktop::kernel
