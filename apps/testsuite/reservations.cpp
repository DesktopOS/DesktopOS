/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <atomic>
#include <base/log.h>
#include <base/memory.h>
#include <base/system/debug.h>
#include <base/system/handle.h>
#include <base/system/pageset.h>
#include <base/system/vmar.h>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <pthread.h>
#include <sys/mman.h>

// What a JavaScript engine and its allocators ask of reservations: memory reserved inaccessible
// and opened later, pages discarded without giving up their addresses, ranges replaced without a
// moment in which another thread can take them, and placement at large alignments. See
// kernel/memory/large-reservations-proposal.md.
namespace desktop::reservations_test {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr int kAnonymous = MAP_PRIVATE | MAP_ANONYMOUS;

struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Large reservations: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }

  bool expect(const char *what, SystemCallError actual, SystemCallError expected) {
    if (actual != expected) {
      base::logError("Large reservations: %s returned %d, expected %d.", what,
                     static_cast<int>(actual), static_cast<int>(expected));
      ++failures;
      return false;
    }
    return true;
  }
};

// Whether a system call can read the byte at `address`, which is whether the process could. The
// byte goes to the debug console.
bool readable(const void *address) {
  size_t read = 0;
  return base::debugWrite(address, 1, &read) != SystemCallError::kFault;
}

// Whether a system call can write a result to `address`. If it can, it writes a zero size_t there.
bool writable(void *address) {
  return base::debugWrite("", 0, static_cast<size_t *>(address)) != SystemCallError::kFault;
}

VmarAllocRequest allocation(VmarHandle vmar, MemoryPermissions protection,
                            MemoryPermissions ceiling, size_t size = kPageSize) {
  VmarAllocRequest request{};
  request.vmar = vmar;
  request.size = size;
  request.protection = protection;
  request.maximumProtection = ceiling;
  return request;
}

// Memory reserved inaccessible and opened later, as V8 commits what it reserved. mmap(PROT_NONE)
// asks for a read/write ceiling, so mprotect opens it; vmarAlloc can ask for a kNoAccess ceiling
// instead, for a guard that can never be opened.
void openInaccessible(Checks &checks) {
  constexpr size_t kPages = 256;
  auto region =
      static_cast<char *>(mmap(nullptr, kPages * kPageSize, PROT_NONE, kAnonymous, -1, 0));
  if (!checks.check(region != MAP_FAILED, "mapping inaccessible memory")) {
    return;
  }

  auto opened = region + 16 * kPageSize;
  checks.check(!readable(opened), "inaccessible memory could be read");
  checks.check(!mprotect(opened, 2 * kPageSize, PROT_READ | PROT_WRITE),
               "opening part of inaccessible memory with mprotect");
  opened[0] = 7;
  checks.check((opened[0] == 7) && !opened[kPageSize], "opened memory reads what was written");
  checks.check(!readable(opened + 2 * kPageSize), "memory past what was opened could be read");
  checks.check(!mprotect(opened, 2 * kPageSize, PROT_NONE), "closing it again");
  checks.check(!readable(opened), "closed memory could be read");
  checks.check(!munmap(region, kPages * kPageSize), "unmapping it");

  uintptr_t reserved = 0;
  VmarHandle vmar;
  if (!checks.expect("Reserving",
                     base::vmarReserve(kCurrentAddressSpace, 16 * kPageSize, 0, &reserved, &vmar),
                     SystemCallError::kSuccess)) {
    return;
  }

  uintptr_t address = 0;
  auto request = allocation(vmar, MemoryPermissions::kNoAccess, MemoryPermissions::kReadWrite);
  if (checks.expect("Allocating inaccessible with a read/write ceiling",
                    base::vmarAlloc(&request, &address), SystemCallError::kSuccess)) {
    checks.expect("Opening it",
                  base::vmarProtect(vmar, address, kPageSize, MemoryPermissions::kReadWrite),
                  SystemCallError::kSuccess);
    checks.check(writable(reinterpret_cast<void *>(address)), "writing what was opened");
    checks.expect("Making it executable, within the handle's rights",
                  base::vmarProtect(vmar, address, kPageSize, MemoryPermissions::kReadExecute),
                  SystemCallError::kSuccess);
  }

  request.maximumProtection = MemoryPermissions::kNoAccess;
  if (checks.expect("Allocating a permanent guard", base::vmarAlloc(&request, &address),
                    SystemCallError::kSuccess)) {
    checks.expect("Opening a permanent guard",
                  base::vmarProtect(vmar, address, kPageSize, MemoryPermissions::kRead),
                  SystemCallError::kAccessDenied);
  }

  request = allocation(vmar, MemoryPermissions::kReadWrite, MemoryPermissions::kRead);
  checks.expect("A ceiling below the protection", base::vmarAlloc(&request, &address),
                SystemCallError::kInvalid);

  request = allocation(vmar, MemoryPermissions::kRead, MemoryPermissions::kRead);
  request.options = kVmarReplace | kVmarExclusive;
  checks.expect("Replacing and exclusive at once", base::vmarAlloc(&request, &address),
                SystemCallError::kInvalid);
  request.options = 1u << 7;
  checks.expect("An unknown option", base::vmarAlloc(&request, &address),
                SystemCallError::kInvalid);

  // A handle that may only allocate makes guards and nothing else, whatever the protection it
  // starts with: the ceiling is what it could become.
  VmarHandle allocator;
  if (checks.expect("Duplicating with kAlloc alone",
                    base::handleDuplicate(vmar, VmarRights::kAlloc, &allocator),
                    SystemCallError::kSuccess)) {
    request = allocation(allocator, MemoryPermissions::kNoAccess, MemoryPermissions::kReadWrite);
    checks.expect("An alloc-only handle asking for a read/write ceiling",
                  base::vmarAlloc(&request, &address), SystemCallError::kAccessDenied);
    request.maximumProtection = MemoryPermissions::kNoAccess;
    checks.expect("An alloc-only handle making a guard", base::vmarAlloc(&request, &address),
                  SystemCallError::kSuccess);
    base::handleClose(allocator);
  }

  base::handleClose(vmar);
}

// Discarding pages while keeping their addresses and protection: madvise(MADV_DONTNEED) and
// vmarDecommit.
void discard(Checks &checks) {
  constexpr size_t kPages = 4;
  auto region = static_cast<char *>(
      mmap(nullptr, kPages * kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0));
  if (!checks.check(region != MAP_FAILED, "mapping memory to discard")) {
    return;
  }

  for (size_t page = 0; page < kPages; ++page) {
    region[page * kPageSize] = static_cast<char>(page + 1);
  }

  checks.check(!madvise(region, kPages * kPageSize, MADV_DONTNEED), "discarding with madvise");
  auto zero = true;
  for (size_t page = 0; page < kPages; ++page) {
    zero = zero && !region[page * kPageSize];
  }
  checks.check(zero, "discarded memory reads as zero");
  region[0] = 9;
  checks.check(region[0] == 9, "discarded memory is still writable");

  // The protection is kept: read-only memory stays read-only once discarded.
  checks.check(!mprotect(region, kPageSize, PROT_READ), "making a page read-only");
  checks.check(!madvise(region, kPageSize, MADV_DONTNEED), "discarding a read-only page");
  checks.check(!region[0], "the read-only page reads as zero");
  checks.check(!writable(region), "the read-only page became writable");

  // posix_madvise may not change what memory holds, so its DONTNEED is only advice.
  region[kPageSize] = 5;
  checks.check(!posix_madvise(region + kPageSize, kPageSize, POSIX_MADV_DONTNEED),
               "advising with posix_madvise");
  checks.check(region[kPageSize] == 5, "posix_madvise discarded memory");

  // A hole refuses the whole range, before anything is discarded.
  checks.check(!munmap(region + 3 * kPageSize, kPageSize), "unmapping the last page");
  errno = 0;
  checks.check((madvise(region, kPages * kPageSize, MADV_DONTNEED) == -1) && (errno == ENOMEM),
               "discarding across a hole is ENOMEM");
  checks.check(region[kPageSize] == 5, "a refused discard changed memory");
  errno = 0;
  checks.check((madvise(region + 1, kPageSize, MADV_DONTNEED) == -1) && (errno == EINVAL),
               "discarding at an unaligned address is EINVAL");
  munmap(region, kPages * kPageSize);

  // A pageset's pages are only unmapped, so a pageset mapping shows them again, and a
  // copy-on-write span goes back to showing them.
  PagesetHandle pageset;
  auto error = base::pagesetCreate(2 * kPageSize, 0, &pageset);
  if (error == SystemCallError::kSuccess) {
    error = base::pagesetAlloc(pageset, 0, 2 * kPageSize);
  }
  uintptr_t reserved = 0;
  VmarHandle vmar;
  if (!checks.expect("Preparing a pageset", error, SystemCallError::kSuccess) ||
      !checks.expect("Reserving",
                     base::vmarReserve(kCurrentAddressSpace, 16 * kPageSize, 0, &reserved, &vmar),
                     SystemCallError::kSuccess)) {
    return;
  }

  VmarMapRequest request{};
  request.vmar = vmar;
  request.size = 2 * kPageSize;
  request.protection = MemoryPermissions::kReadWrite;
  request.maximumProtection = MemoryPermissions::kReadWrite;
  request.cache = MemoryCache::kWriteBack;
  request.pageset = pageset;
  uintptr_t shared = 0;
  if (checks.expect("Mapping the pageset", base::vmarMap(&request, &shared),
                    SystemCallError::kSuccess)) {
    strcpy(reinterpret_cast<char *>(shared), "pageset");
    checks.expect("Decommitting the mapping", base::vmarDecommit(vmar, shared, 2 * kPageSize),
                  SystemCallError::kSuccess);
    checks.check(!strcmp(reinterpret_cast<char *>(shared), "pageset"),
                 "a decommitted pageset mapping shows the pageset again");
  }

  request.protection = MemoryPermissions::kRead;
  request.maximumProtection = MemoryPermissions::kRead;
  uintptr_t copied = 0;
  uintptr_t made = 0;
  if (checks.expect("Mapping it read-only", base::vmarMap(&request, &copied),
                    SystemCallError::kSuccess) &&
      checks.expect(
          "Making that copy-on-write",
          base::vmarAlloc(vmar, copied, 2 * kPageSize, MemoryPermissions::kReadWrite, &made),
          SystemCallError::kSuccess)) {
    strcpy(reinterpret_cast<char *>(copied), "private");
    checks.check(!strcmp(reinterpret_cast<char *>(shared), "pageset"), "the copy was shared");
    checks.expect("Decommitting the copy", base::vmarDecommit(vmar, copied, 2 * kPageSize),
                  SystemCallError::kSuccess);
    checks.check(!strcmp(reinterpret_cast<char *>(copied), "pageset"),
                 "a decommitted copy-on-write span shows the pageset again");
  }

  // Discarding replaces what memory holds, so it needs kWrite.
  VmarHandle reader;
  if (checks.expect("Duplicating without kWrite",
                    base::handleDuplicate(vmar, VmarRights::kRead | VmarRights::kAlloc, &reader),
                    SystemCallError::kSuccess)) {
    checks.expect("Decommitting without kWrite", base::vmarDecommit(reader, shared, kPageSize),
                  SystemCallError::kAccessDenied);
    base::handleClose(reader);
  }
  checks.expect("Decommitting a hole",
                base::vmarDecommit(vmar, reserved + 12 * kPageSize, kPageSize),
                SystemCallError::kNotFound);

  base::handleClose(vmar);
  base::handleClose(pageset);
}

struct Race {
  std::atomic<bool> stop{false};
  uintptr_t start = 0;
  uintptr_t limit = 0;
  std::atomic<int> landed{0};
  std::atomic<int> mapped{0};
};

// Takes and gives back single pages for as long as the race runs, noting any that landed in the
// range being replaced. Placement takes the lowest free address, so a range that was free for an
// instant would be taken.
void *mapAlongside(void *context) {
  auto &race = *static_cast<Race *>(context);
  while (!race.stop.load(std::memory_order_relaxed)) {
    auto page = mmap(nullptr, kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0);
    if (page == MAP_FAILED) {
      continue;
    }

    auto at = reinterpret_cast<uintptr_t>(page);
    if ((at >= race.start) && (at < race.limit)) {
      race.landed.fetch_add(1, std::memory_order_relaxed);
    }
    race.mapped.fetch_add(1, std::memory_order_relaxed);
    munmap(page, kPageSize);
  }
  return nullptr;
}

// MAP_FIXED replaces a range in one step, and a hint never returns memory already in use.
void replace(Checks &checks) {
  constexpr size_t kPages = 16;
  constexpr int kRounds = 1000;

  auto region = static_cast<char *>(
      mmap(nullptr, kPages * kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0));
  if (!checks.check(region != MAP_FAILED, "mapping memory to replace")) {
    return;
  }

  Race race;
  race.start = reinterpret_cast<uintptr_t>(region);
  race.limit = race.start + kPages * kPageSize;
  pthread_t mapper;
  if (!checks.check(!pthread_create(&mapper, nullptr, mapAlongside, &race),
                    "starting a thread to race")) {
    munmap(region, kPages * kPageSize);
    return;
  }

  auto stayed = true;
  for (int round = 0; round < kRounds; ++round) {
    region[(round % kPages) * kPageSize] = 1;
    auto replaced =
        mmap(region, kPages * kPageSize, PROT_READ | PROT_WRITE, kAnonymous | MAP_FIXED, -1, 0);
    stayed = stayed && (replaced == region) && !region[(round % kPages) * kPageSize];
  }

  race.stop.store(true, std::memory_order_relaxed);
  pthread_join(mapper, nullptr);
  checks.check(stayed, "MAP_FIXED did not replace the range with zeroed memory in place");
  if (race.landed.load()) {
    base::logError("Large reservations: %d of %d pages mapped during MAP_FIXED landed inside it.",
                   race.landed.load(), race.mapped.load());
    ++checks.failures;
  }

  // A hint at memory in use is not taken.
  auto hinted = mmap(region, kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0);
  checks.check((hinted != MAP_FAILED) && (hinted != region), "a hint returned memory in use");
  if (hinted != MAP_FAILED) {
    munmap(hinted, kPageSize);
  }
  munmap(region, kPages * kPageSize);

  // Replacing a pageset mapping leaves anonymous memory and the pageset as it was.
  PagesetHandle pageset;
  auto error = base::pagesetCreate(kPageSize, 0, &pageset);
  if (error == SystemCallError::kSuccess) {
    error = base::pagesetAlloc(pageset, 0, kPageSize);
  }
  uintptr_t reserved = 0;
  VmarHandle vmar;
  if (!checks.expect("Preparing a pageset", error, SystemCallError::kSuccess) ||
      !checks.expect("Reserving",
                     base::vmarReserve(kCurrentAddressSpace, 16 * kPageSize, 0, &reserved, &vmar),
                     SystemCallError::kSuccess)) {
    return;
  }

  VmarMapRequest map{};
  map.vmar = vmar;
  map.size = kPageSize;
  map.protection = MemoryPermissions::kReadWrite;
  map.maximumProtection = MemoryPermissions::kReadWrite;
  map.cache = MemoryCache::kWriteBack;
  map.pageset = pageset;
  uintptr_t first = 0;
  uintptr_t second = 0;
  if (checks.expect("Mapping the pageset", base::vmarMap(&map, &first),
                    SystemCallError::kSuccess) &&
      checks.expect("Mapping it again", base::vmarMap(&map, &second), SystemCallError::kSuccess)) {
    strcpy(reinterpret_cast<char *>(first), "pageset");

    auto request = allocation(vmar, MemoryPermissions::kReadWrite, MemoryPermissions::kReadWrite);
    request.requestedStart = first;
    request.options = kVmarExclusive;
    uintptr_t address = 0;
    checks.expect("Allocating exclusively over a mapping", base::vmarAlloc(&request, &address),
                  SystemCallError::kExists);
    checks.check(!strcmp(reinterpret_cast<char *>(first), "pageset"),
                 "a refused exclusive allocation changed the mapping");

    request.options = kVmarReplace;
    checks.expect("Replacing a mapping", base::vmarAlloc(&request, &address),
                  SystemCallError::kSuccess);
    checks.check(!*reinterpret_cast<char *>(first), "the replaced mapping reads as zero");
    checks.check(!strcmp(reinterpret_cast<char *>(second), "pageset"),
                 "replacing one mapping changed the pageset");
  }

  base::handleClose(vmar);
  base::handleClose(pageset);
}

// Reservations and allocations placed at a multiple of a large power of two, as the V8 sandbox (4
// GB) and PartitionAlloc's pools (32 GiB) are.
void align(Checks &checks) {
  constexpr size_t kGigabyte = size_t{1} << 30;

  for (auto alignment : {4 * kGigabyte, 32 * kGigabyte}) {
    uintptr_t start = 0;
    VmarHandle vmar;
    if (!checks.expect("Reserving at a large alignment",
                       base::vmarReserve(kCurrentAddressSpace, alignment, alignment, &start, &vmar),
                       SystemCallError::kSuccess)) {
      continue;
    }

    checks.check(!(start % alignment), "an aligned reservation was not aligned");

    auto request =
        allocation(vmar, MemoryPermissions::kReadWrite, MemoryPermissions::kReadWrite, kPageSize);
    request.alignment = 64 * 1024;
    uintptr_t first = 0;
    uintptr_t second = 0;
    checks.expect("Allocating at 64 KB", base::vmarAlloc(&request, &first),
                  SystemCallError::kSuccess);
    checks.expect("Allocating at 64 KB again", base::vmarAlloc(&request, &second),
                  SystemCallError::kSuccess);
    checks.check(!(first % request.alignment) && !(second % request.alignment) && (first != second),
                 "aligned allocations were not aligned");

    request.requestedStart = start + kPageSize;
    uintptr_t rejected = 0;
    checks.expect("A requested start off the alignment", base::vmarAlloc(&request, &rejected),
                  SystemCallError::kInvalid);
    request.requestedStart = 0;
    request.alignment = 3 * kPageSize;
    checks.expect("An alignment that is not a power of two", base::vmarAlloc(&request, &rejected),
                  SystemCallError::kInvalid);
    request.alignment = 1024;
    checks.expect("An alignment below a page", base::vmarAlloc(&request, &rejected),
                  SystemCallError::kInvalid);

    base::handleClose(vmar);
  }

  uintptr_t start = 4 * kGigabyte + kPageSize;
  VmarHandle vmar;
  checks.expect("Requesting a reservation off its alignment",
                base::vmarReserve(kCurrentAddressSpace, kPageSize, 4 * kGigabyte, &start, &vmar),
                SystemCallError::kInvalid);
  start = 0;
  checks.expect("An alignment larger than user space",
                base::vmarReserve(kCurrentAddressSpace, kPageSize, size_t{1} << 62, &start, &vmar),
                SystemCallError::kInvalid);
}
} // namespace
} // namespace desktop::reservations_test

int useLargeReservations() {
  using namespace desktop::reservations_test;
  Checks checks;
  openInaccessible(checks);
  discard(checks);
  replace(checks);
  align(checks);
  return checks.failures;
}
