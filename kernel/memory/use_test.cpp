/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pages in use self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/address_space.h>
#include <kernel/pager.h>
#include <kernel/port.h>
#include <kernel/process.h>
#include <kernel/vmar.h>

#ifdef DBG
namespace desktop::kernel {
namespace {
constexpr size_t kPages = 8;
constexpr size_t kUsed = 3;
constexpr size_t kBytes = kPages * kPageSize;

void expect(bool condition, const char *message) {
  if (!condition) {
    panic(message);
  }
}

// Records that the first `count` pages from `start` were used, as the processor does.
void use(AddressSpace &space, uintptr_t start, size_t count) {
#ifdef __x86_64__
  constexpr uint64_t kAccessed = uint64_t{1} << 5;
#else
  constexpr uint64_t kAccessed = uint64_t{1} << 10;
#endif

  for (size_t page = 0; page < count; ++page) {
    auto entry = findUserPte(space.root(), reinterpret_cast<void *>(start + page * kPageSize));
    expect(entry && entry->present(), "A page to use is not mapped");
    __atomic_fetch_or(reinterpret_cast<uint64_t *>(entry), kAccessed, __ATOMIC_RELAXED);
  }
}

void touch(AddressSpace &space, uintptr_t start, bool write) {
  for (size_t page = 0; page < kPages; ++page) {
    expect(space.fault(reinterpret_cast<void *>(start + page * kPageSize), write, false, false)
               .resolved,
           "A page of a test process could not be produced");
  }
}

uintptr_t map(AddressSpace &space, Vmar &vmar, const PagesetRef &pageset,
              MemoryPermissions permissions) {
  auto start = space.mapIn(vmar, 0, kBytes, permissions, permissions, MemoryCache::kWriteBack,
                           pageset, 0, false);
  expect(start, "A test process has no room for a mapping");
  return start;
}
} // namespace

// Checks that what is passed over as in use is what was used since it was last passed, for each
// kind of memory a sweep takes. The sweep's own thread runs it before its first sweep, so nothing
// else passes these pages.
void pagesInUseSelfTest() {
  if (!recordsAccesses()) {
    return;
  }

  auto process = Process::create("PagesInUseTest");
  auto &space = process->addressSpace();
  space.setArena(kUserArenaStart, kUserMappingLimit);
  VmarRef vmar;
  expect(space.reserve(0, 4 * kBytes, 0, vmar), "A test process has no room for a reservation");

  // Private memory. The first walk only learns: whatever it passes counts as used until then.
  auto own = space.allocateIn(*vmar, 0, kBytes, MemoryPermissions::kReadWrite,
                              MemoryPermissions::kReadWrite, 0, 0);
  touch(space, own, true);
  auto walk = [&space](uint64_t now, Take take) {
    size_t budget = SIZE_MAX;
    space.compressSome(kPages, budget, now, take);
    return space.compressedPages();
  };
  use(space, own, kPages);
  expect(!walk(1, Take::kNone), "A walk that takes nothing compressed a page");
  use(space, own, kUsed);
  expect(walk(2, Take::kUnused) == kPages - kUsed,
         "A walk did not compress exactly the private pages not used since the last");
  expect(walk(3, Take::kUnused) == kPages, "A walk left private pages no longer used");
  expect(!space.rested(4, 2) && space.rested(5, 2), "A walk was not dated by when it ended");

  // Anonymous memory in a pageset, whose records are in the entries of whatever maps it.
  auto anonymous = Pageset::createAnonymous(kBytes);
  anonymous->allocate(0, kBytes);
  auto shown = map(space, *vmar, anonymous, MemoryPermissions::kReadWrite);
  touch(space, shown, true);
  auto left = [&space, shown]() {
    size_t present = 0;
    for (size_t page = 0; page < kPages; ++page) {
      auto entry = findUserPte(space.root(), reinterpret_cast<void *>(shown + page * kPageSize));
      present += entry && entry->present();
    }
    return present;
  };
  use(space, shown, kPages);
  anonymous->compressSome(kPages, 1, Take::kNone);
  expect(left() == kPages, "A walk that takes nothing compressed a pageset's page");
  use(space, shown, kUsed);
  anonymous->compressSome(kPages, 2, Take::kUnused);
  expect(left() == kUsed, "A walk did not compress exactly the pageset's pages not used since");
  anonymous->compressSome(kPages, 3, Take::kUnused);
  expect(!left(), "A walk left a pageset's pages no longer used");

  // A file. A page used once stays for one more lap, and one used on two laps for longer.
  auto pager = Pager::create(Port::create());
  auto file = Pageset::createPaged(pager->state(), 0, kBytes);
  auto supply = [&file]() {
    auto contents = Pageset::createAnonymous(kBytes);
    contents->allocate(0, kBytes);
    for (size_t page = 0; page < kPages; ++page) {
      contents->fault(page * kPageSize, true);
    }
    file->supply(0, *contents, 0, kBytes);
  };
  auto lap = [&file](uint64_t now, Take take) {
    size_t budget = SIZE_MAX;
    return file->reclaimSome(kPages, take, 0, now, budget);
  };
  supply();
  auto read = map(space, *vmar, file, MemoryPermissions::kRead);
  touch(space, read, false);
  use(space, read, kPages);
  expect(!lap(1, Take::kUnused), "A lap dropped file pages used since they were read");
  use(space, read, kUsed);
  expect(lap(2, Take::kUnused) == kPages - kUsed,
         "A lap did not drop exactly the file pages used once and not again");
  expect(!lap(3, Take::kUnused) && !lap(4, Take::kSeldomUsed),
         "A lap dropped file pages in regular use for having missed one");

  // They go once laps that lower their counts have passed, well apart.
  constexpr uint64_t kLong = 20000000;
  size_t dropped = 0;
  for (uint64_t at = 1; at <= 6; ++at) {
    dropped += lap(at * kLong, Take::kUnused);
  }
  expect(dropped == kUsed, "File pages were kept long after they were last used");

  // One wanted back at once was in use whatever its record says, until it is needed more.
  supply();
  expect(!lap(7 * kLong, Take::kSeldomUsed) && !lap(7 * kLong, Take::kUnused),
         "File pages read back as soon as they were dropped were dropped again");
  expect(lap(7 * kLong, Take::kAny) == kPages, "File pages in use could not be dropped at all");

  file->detach(true);
  DbgPrintf("Sweeps tell private, shared and file pages in use from those that are not");
}
} // namespace desktop::kernel
#endif
