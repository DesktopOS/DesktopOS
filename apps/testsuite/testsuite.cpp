#include "../../drivers/firmwarefb/pixels.h"
/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System test program
 *   Desktop Core Program
 **********************************************************/
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/ioport.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/object.h>
#include <base/pager.h>
#include <base/pageset.h>
#include <base/pathwatch.h>
#include <base/port.h>
#include <base/system/futex.h>
#include <base/system/object.h>
#include <base/system/system.h>
#include <base/system/timer.h>
#include <base/system/trace.h>
#include <base/thread.h>
#include <base/timer.h>
#include <base/trace.h>
#include <base/vfs.h>
// For the declaration of main. A program cannot just define one: see the comment on it there.
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/envelope.h>
#include <base/rpc/server.h>
#include <base/system/debug.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#ifdef __x86_64__
#include <base/system/numbers.h>
#endif
#include <base/vmar.h>
// For MemoryPermissions and MemoryCache, which the mapping request carries as numbers.
#include "../../drivers/usbhid/report.h"
#include "../../services/compositor/frame.h"
#include "../../services/console/escape.h"
#include "../../services/console/input.h"

#include <algorithm>
#include <atomic>
#include <block.capnp.h>
#include <block.rpc.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <cmath>
#include <console.capnp.h>
#include <console.rpc.h>
#include <desktop/boot_archive.h>
#include <desktop/device_table.h>
#include <desktop/types.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <dirent.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <entropy.capnp.h>
#include <entropy.rpc.h>
#include <errno.h>
#include <fcntl.h>
#ifdef __x86_64__
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#endif
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem>
#include <fstream>
#include <icons/cursors.h>
#include <iostream>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <malloc.h>
#include <mutex>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
#include <poll.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <pthread.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <signal.h>
#include <stats.capnp.h>
#include <stats.rpc.h>
#include <stdexcept>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <testservice.capnp.h>
#include <testservice.rpc.h>
#include <thread>
#include <time.h>
#include <typeinfo>
#include <unistd.h>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <volume.capnp.h>
#include <volume.rpc.h>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/geometry.h>
#include <window/window.h>

namespace desktop {
int testWindowPresentation();
int testRuntimeObjects();
} // namespace desktop

// System integration tests, running in a dynamically linked process built by Loader.
// Failures and suite results use the captured debug console.

// The checks below say considerably more than a person watching a test run needs to see. Keep that
// detail available when Test's debug logging is enabled without turning the program's output into
// a transcript of every system call. Unlike the logging entry points, the old printf calls include
// their own newline, so remove the trailing one before handing the message to the logger.
static void debugf(const char *format, ...) __attribute__((format(printf, 1, 2)));

static void debugf(const char *format, ...) {
  if (!desktop::base::logEnabled(desktop::base::LogLevel::kDebug)) {
    return;
  }

  char message[desktop::base::kMaxLogLength];
  va_list arguments;
  va_start(arguments, format);
  auto used = vsnprintf(message, sizeof(message), format, arguments);
  va_end(arguments);

  if (used < 0) {
    return;
  }

  auto length = std::min(static_cast<size_t>(used), sizeof(message) - 1);
  while (length && message[length - 1] == '\n') {
    --length;
  }

  desktop::base::logDebug("%.*s", static_cast<int>(length), message);
}

// Storage the linker puts in PT_GNU_RELRO. That range is writable while the loader applies its
// relocations and has to be read-only by the time main runs. Naming the section explicitly keeps
// this a direct test of that contract rather than an incidental test of whichever variables the
// toolchain currently chooses to put there.
[[gnu::used, gnu::section(".data.rel.ro")]] static size_t RelroProbe = 0x52454c524f;

static int protectRelocations() {
  const char output[] = "A write through a RELRO address must fail.\n";
  auto destination = reinterpret_cast<size_t *>(&RelroProbe);
  auto result = desktop::base::debugWrite(output, sizeof(output) - 1, destination);

  debugf("Writing through RELRO: %ld (expected %ld).\n", static_cast<long>(result),
         static_cast<long>(desktop::SystemCallError::kAccess));
  return result == desktop::SystemCallError::kAccess ? 0 : 1;
}

// Exercises reservations and the memory that comes out of them.
//
// The interesting property is that none of it is backed until it is read or written: vmarAlloc
// records what the addresses are for and the page fault handler produces the pages. So the first
// read below is the demand path running, and it has to see zeroes -- which is what the C library
// depends on for a thread control block it reads before it writes.
static int useMemory() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kRegionSize = 4 * kPageSize;

  desktop::VmarHandle libraryVmar;
  auto error = desktop::base::processVmar(&libraryVmar);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("processVmar failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("The C library allocates out of reservation %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(libraryVmar)));

  // A reservation of this program's own, in its own address space. The handle has to be closed: the
  // one processVmar hands back belongs to the base library, this one does not.
  uintptr_t reserved = 0;
  desktop::VmarHandle vmar;
  error =
      desktop::base::vmarReserve(desktop::kCurrentAddressSpace, 64 * kPageSize, &reserved, &vmar);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("vmarReserve failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Reserved %llu pages at %p, handle %llu.\n", 64ull, reinterpret_cast<void *>(reserved),
         static_cast<unsigned long long>(static_cast<uint64_t>(vmar)));

  uintptr_t start = 0;
  error = desktop::base::vmarAlloc(
      vmar, 0, kRegionSize, static_cast<long>(desktop::MemoryPermissions::kReadWrite), &start);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("vmarAlloc failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Read before write. Nothing is mapped here yet, so this is a page fault the kernel resolves, and
  // the value proves the page it produced was a fresh one rather than somebody's old contents.
  auto memory = reinterpret_cast<unsigned char *>(start);
  debugf("Allocated %p, which reads as %u before anything writes to it.\n",
         reinterpret_cast<void *>(start), memory[0]);

  strcpy(reinterpret_cast<char *>(memory + kPageSize), "Written to demand paged memory.");
  debugf("%s\n", reinterpret_cast<char *>(memory + kPageSize));

  // Allocating over memory that is already allocated is not an error and does not disturb it: the
  // pages already spoken for are skipped rather than replaced, which is what the second page below
  // still holding its string shows.
  uintptr_t again = 0;
  error =
      desktop::base::vmarAlloc(vmar, start + kPageSize, kRegionSize,
                               static_cast<long>(desktop::MemoryPermissions::kReadWrite), &again);
  debugf("Allocating across what is already there: %ld, at %p, which still says \"%s\".\n",
         static_cast<long>(error), reinterpret_cast<void *>(again),
         reinterpret_cast<char *>(memory + kPageSize));

  // A start outside the reservation is kOutOfBounds, which is ERANGE, which is 34; one that is not
  // page aligned is kInvalid, which is EINVAL, which is 22.
  uintptr_t rejected = 0;
  debugf("Allocating outside the reservation: %ld. Unaligned: %ld.\n",
         static_cast<long>(desktop::base::vmarAlloc(
             vmar, reserved + (1 << 20), kPageSize,
             static_cast<long>(desktop::MemoryPermissions::kReadWrite), &rejected)),
         static_cast<long>(desktop::base::vmarAlloc(
             vmar, start + 1, kPageSize, static_cast<long>(desktop::MemoryPermissions::kReadWrite),
             &rejected)));

  // Protection belongs to the allocation from the beginning, and is also its immutable ceiling.
  // A kernel write through a read-only address is refused, and neither it nor an inaccessible
  // allocation can later be raised above what it began with.
  uintptr_t readOnly = 0;
  error = desktop::base::vmarAlloc(vmar, reserved + 32 * kPageSize, kPageSize,
                                   static_cast<long>(desktop::MemoryPermissions::kRead), &readOnly);
  const char protectedMessage[] = "This must not be written into read-only memory.\n";
  auto readOnlyWrite = desktop::base::debugWrite(protectedMessage, sizeof(protectedMessage) - 1,
                                                 reinterpret_cast<size_t *>(readOnly));
  auto readOnlyRaise = desktop::base::vmarProtect(
      vmar, readOnly, kPageSize, static_cast<long>(desktop::MemoryPermissions::kReadWrite));

  uintptr_t inaccessible = 0;
  auto noAccess = desktop::base::vmarAlloc(vmar, reserved + 33 * kPageSize, kPageSize,
                                           static_cast<long>(desktop::MemoryPermissions::kNoAccess),
                                           &inaccessible);
  size_t inaccessibleRead = 0;
  auto refusedRead =
      desktop::base::debugWrite(reinterpret_cast<void *>(inaccessible), 1, &inaccessibleRead);
  auto noAccessRaise = desktop::base::vmarProtect(
      vmar, inaccessible, kPageSize, static_cast<long>(desktop::MemoryPermissions::kRead));

  if ((error != desktop::SystemCallError::kSuccess) ||
      (readOnlyWrite != desktop::SystemCallError::kAccess) ||
      (readOnlyRaise != desktop::SystemCallError::kAccess) ||
      (noAccess != desktop::SystemCallError::kSuccess) ||
      (refusedRead != desktop::SystemCallError::kAccess) ||
      (noAccessRaise != desktop::SystemCallError::kAccess) ||
      (desktop::base::vmarAlloc(vmar, reserved + 34 * kPageSize, kPageSize, -1, &rejected) !=
       desktop::SystemCallError::kInvalid)) {
    debugf("Creating protected allocations failed: %ld, %ld, %ld, %ld, %ld, %ld.\n",
           static_cast<long>(error), static_cast<long>(readOnlyWrite),
           static_cast<long>(readOnlyRaise), static_cast<long>(noAccess),
           static_cast<long>(refusedRead), static_cast<long>(noAccessRaise));
    return 1;
  }

  // kNoAccess conveys no way to reach memory, so a VMAR handle carrying only kAlloc is enough to
  // create it. The same handle cannot create a readable mapping.
  desktop::VmarHandle allocator;
  error = desktop::base::handleDuplicate(vmar, desktop::VmarRights::kAlloc, &allocator);
  uintptr_t guard = 0;
  auto guardResult = error == desktop::SystemCallError::kSuccess
                         ? desktop::base::vmarAlloc(
                               allocator, reserved + 35 * kPageSize, kPageSize,
                               static_cast<long>(desktop::MemoryPermissions::kNoAccess), &guard)
                         : error;
  auto readableResult =
      desktop::base::vmarAlloc(allocator, reserved + 36 * kPageSize, kPageSize,
                               static_cast<long>(desktop::MemoryPermissions::kRead), &rejected);
  if ((guardResult != desktop::SystemCallError::kSuccess) ||
      (readableResult != desktop::SystemCallError::kAccess)) {
    debugf("Allocating through an alloc-only VMAR failed: %ld, %ld.\n",
           static_cast<long>(guardResult), static_cast<long>(readableResult));
    return 1;
  }
  desktop::base::handleClose(allocator);

  // A pointer into memory that has never been touched, handed to the kernel as somewhere to put a
  // result. The kernel reaches user memory through its own mapping of the page rather than through
  // this address space, so it has to take the fault the program would have taken; without that this
  // is an unmapped page and the call is EFAULT.
  auto written = reinterpret_cast<size_t *>(start + 2 * kPageSize);
  const char message[] = "A result written into a page nothing has touched.\n";
  error = desktop::base::debugWrite(message, sizeof(message) - 1, written);
  debugf("Writing through an untouched page: %ld, %llu bytes.\n", static_cast<long>(error),
         static_cast<unsigned long long>(*written));

  // Releasing gives the addresses back rather than only the pages, so the next allocation of the
  // same size lands in the same place.
  debugf("Releasing it: %ld.\n",
         static_cast<long>(desktop::base::vmarFree(vmar, start, 5 * kPageSize)));

  uintptr_t reused = 0;
  error = desktop::base::vmarAlloc(
      vmar, 0, kRegionSize, static_cast<long>(desktop::MemoryPermissions::kReadWrite), &reused);
  debugf("Allocating again: %ld, at %p, which is %s the first address.\n", static_cast<long>(error),
         reinterpret_cast<void *>(reused), (reused == start) ? "the same as" : "different from");

  // And the page is zero again, because releasing it released the page behind it too.
  debugf("It reads as %u.\n", *reinterpret_cast<unsigned char *>(reused));

  debugf("Closing the reservation: %ld.\n", static_cast<long>(desktop::base::handleClose(vmar)));

  // The handle named the only reference to the reservation, so it names nothing now and neither
  // does the memory that came out of it. Touching that memory would kill this thread, which is
  // correct and not something a program that wants to keep running should demonstrate.
  debugf("Allocating from the closed reservation: %ld.\n",
         static_cast<long>(desktop::base::vmarAlloc(
             vmar, 0, kPageSize, static_cast<long>(desktop::MemoryPermissions::kReadWrite),
             &rejected)));

  return 0;
}

// What the system says about its own memory.
static int useMemoryInfo() {
  int failures = 0;

  desktop::SystemMemoryInfo info = {};
  if (auto error = desktop::base::systemMemoryInfo(&info);
      error != desktop::SystemCallError::kSuccess) {
    debugf("systemMemoryInfo failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  desktop::base::logInfo(
      "Memory: %llu of %llu pages free, %llu in the kernel, %llu fault reclaim(s).",
      static_cast<unsigned long long>(info.freePages),
      static_cast<unsigned long long>(info.totalPages),
      static_cast<unsigned long long>(info.kernelPages),
      static_cast<unsigned long long>(info.faultReclaims));

  failures += info.pageSize != 0x1000;
  failures += !info.totalPages;
  failures += !info.freePages;
  failures += info.freePages > info.totalPages;

  // The kernel has an address space of its own and never gives all of it back, so this is never
  // zero and never more than there is.
  failures += !info.kernelPages;
  failures += info.kernelPages > info.totalPages;

  // What is held compressed and what holds it. Neither can exceed the machine, and the second can
  // never exceed the first: a store page holds at least two pages' worth by construction, which is
  // what the largest size class being the largest that fits twice is for.
  failures += info.compressedPages > info.totalPages;
  failures += info.storePages > info.totalPages;
  failures += info.storePages > info.compressedPages;

  // The out pointer is proved writable before anything is reported through it, so a bad one is
  // refused rather than half written.
  failures += desktop::base::systemMemoryInfo(nullptr) != desktop::SystemCallError::kAccess;

  return failures;
}

// What the boot loader was told to hand the kernel, which is where somebody who is not the author
// says what this run should do.
static int useCommandLine() {
  int failures = 0;

  // Nothing but the length, which is how a caller finds out how much to ask for.
  size_t length = 0;
  if (auto error = desktop::base::systemCommandLine(nullptr, 0, &length);
      error != desktop::SystemCallError::kSuccess) {
    debugf("systemCommandLine failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  std::string line(length + 1, '\0');
  size_t reported = 0;
  if (auto error = desktop::base::systemCommandLine(line.data(), line.size(), &reported);
      error != desktop::SystemCallError::kSuccess) {
    debugf("systemCommandLine failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  // The whole line, terminated, and the same length as the call that reported nothing else.
  failures += reported != length;
  failures += strlen(line.c_str()) != length;
  line.resize(length);

  desktop::base::logInfo("The command line is \"%s\".", line.c_str());

  // A buffer smaller than the line is filled and terminated rather than refused, and the length
  // still says how much there was -- which is what tells the caller it saw only part of it.
  if (length) {
    char narrow[2] = {'\x7f', '\x7f'};
    failures += desktop::base::systemCommandLine(narrow, sizeof(narrow), &reported) !=
                desktop::SystemCallError::kSuccess;
    failures += reported != length;
    failures += narrow[0] != line[0];
    failures += narrow[1] != '\0';
  }

  // The out pointer is proved writable before anything is reported through it, so a bad one is
  // refused rather than half written.
  failures +=
      desktop::base::systemCommandLine(nullptr, 0, nullptr) != desktop::SystemCallError::kAccess;

  return failures;
}

// Creates and fills a pageset with a recognizable pattern. Reuses the reservation
// on subsequent calls so the caller can release all mappings together.
static desktop::SystemCallError makeFilledPageset(size_t pages, char pattern,
                                                  desktop::PagesetHandle *pageset,
                                                  desktop::VmarHandle *vmar, uintptr_t *at,
                                                  desktop::VmarHandle existing = {}) {
  constexpr size_t kPageSize = 0x1000;
  auto extent = pages * kPageSize;

  auto error = desktop::base::pagesetCreate(extent, pageset);
  if (error != desktop::SystemCallError::kSuccess) {
    return error;
  }

  error = desktop::base::pagesetAlloc(*pageset, 0, extent);
  if (error != desktop::SystemCallError::kSuccess) {
    return error;
  }

  auto reservation = existing;
  if (!existing.isValid()) {
    uintptr_t start = 0;
    error =
        desktop::base::vmarReserve(desktop::kCurrentAddressSpace, 4 * extent, &start, &reservation);
    if (error != desktop::SystemCallError::kSuccess) {
      return error;
    }

    if (vmar) {
      *vmar = reservation;
    }
  }

  desktop::VmarMapRequest request{};
  request.vmar = reservation;
  request.size = extent;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kReadWrite);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = *pageset;

  error = desktop::base::vmarMap(&request, at);
  if (error != desktop::SystemCallError::kSuccess) {
    return error;
  }

  // Every page, because a page nothing wrote holds no pattern to lose.
  auto bytes = reinterpret_cast<volatile char *>(*at);
  for (size_t page = 0; page < pages; ++page) {
    bytes[page * kPageSize] = pattern;
  }

  return desktop::SystemCallError::kSuccess;
}

// What offering memory to the system means while the system does not need it.
//
// Volatile memory is memory a program is holding only because it was cheaper to keep than to
// rebuild. Offering it puts its pages among what the system counts as available; taking the offer
// back says whether they are still there. Nothing has asked for them here, so they are.
static int offersVolatileMemory() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kCachePages = 64;
  constexpr char kPattern = 0x5a;

  debugf("Offering memory nothing needs:\n");
  int failures = 0;

  desktop::PagesetHandle offered;
  desktop::VmarHandle vmar;
  uintptr_t offeredAt = 0;
  auto built = makeFilledPageset(kCachePages, kPattern, &offered, &vmar, &offeredAt);
  if (built != desktop::SystemCallError::kSuccess) {
    debugf("  building the cache failed with %ld.\n", static_cast<long>(built));
    return 1;
  }

  desktop::SystemMemoryInfo before = {};
  if (auto error = desktop::base::systemMemoryInfo(&before);
      error != desktop::SystemCallError::kSuccess) {
    debugf("  systemMemoryInfo failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  long retained = 0;
  failures += desktop::base::pagesetSetVolatile(offered, 1, &retained) !=
              desktop::SystemCallError::kSuccess;
  failures += !retained;

  desktop::SystemMemoryInfo during = {};
  desktop::base::systemMemoryInfo(&during);
  if (during.cachedPages != before.cachedPages + kCachePages) {
    debugf("  offering %zu page(s) moved the cache from %llu to %llu.\n", kCachePages,
           static_cast<unsigned long long>(before.cachedPages),
           static_cast<unsigned long long>(during.cachedPages));
    ++failures;
  }

  // Taken back, with nothing having needed it in between: the pages are the program's again, and
  // they still say what was written into them.
  failures += desktop::base::pagesetSetVolatile(offered, 0, &retained) !=
              desktop::SystemCallError::kSuccess;
  if (!retained) {
    debugf("  a volatile cache was taken while the machine had room to spare.\n");
    ++failures;
  }

  auto bytes = reinterpret_cast<const volatile char *>(offeredAt);
  for (size_t page = 0; page < kCachePages; ++page) {
    if (bytes[page * kPageSize] != kPattern) {
      debugf("  offered page %zu came back changed.\n", page);
      ++failures;
      break;
    }
  }

  desktop::SystemMemoryInfo after = {};
  desktop::base::systemMemoryInfo(&after);
  if (after.cachedPages != before.cachedPages) {
    debugf("  taking the offer back left the cache at %llu against %llu.\n",
           static_cast<unsigned long long>(after.cachedPages),
           static_cast<unsigned long long>(before.cachedPages));
    ++failures;
  }

  failures += desktop::base::vmarFree(vmar, offeredAt, kCachePages * kPageSize) !=
              desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(vmar) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(offered) != desktop::SystemCallError::kSuccess;

  debugf("  %zu offered page(s) came back whole.\n", kCachePages);
  return failures;
}

// And what it means when the system does need it.
//
// The machine is told to believe it has no memory left rather than actually being emptied. Every
// path this came for reads one number -- free pages, plus the cache for the level -- and
// systemSimulateShortage is subtracted from it, so the sweep compresses and reclaims and the level
// moves exactly as they would against a real shortage. See kernel/memory/memory.md.
//
// Taking the memory for real is what this used to do, and it was the least reliable test in the
// suite. Emptying the machine refuses allocations in every other process at the same time --
// DesktopFs, Volumes, the Compositor -- across paths that are not all hardened for it, so a failure
// here was as likely to be a service dying as anything about reclamation. It also took minutes,
// because it faulted in every page the machine had one at a time.
//
// What is given up: nothing here proves that an allocation which genuinely cannot be answered
// reclaims a page. That path is endsAProcessOverItsLimit's, which reaches it with a bounded process
// rather than a bounded machine.
static int purgesVolatileUnderPressure() {
  constexpr size_t kPageSize = 0x1000;

  // How long to wait for the sweep, which looks every 250 ms. Generous: what is being waited for is
  // one tick, and a machine that has not managed one in five seconds has something else wrong.
  constexpr int kSweepAttempts = 100;
  constexpr long kSweepPause = 50 * 1000 * 1000;

  debugf("Telling the machine its memory is gone:\n");
  int failures = 0;

  desktop::SystemMemoryInfo before = {};
  if (auto error = desktop::base::systemMemoryInfo(&before);
      error != desktop::SystemCallError::kSuccess) {
    debugf("  systemMemoryInfo failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // At rest, with the machine having read a great many files by now.
  failures += before.pressure != desktop::MemoryPressure::kNormal;
  failures += !before.cachedPages;

  // Two caches of the same size: one offered to the system and one not. What separates them by the
  // end is the whole of what volatile memory means.
  constexpr size_t kCachePages = 64;
  constexpr char kPattern = 0x5a;
  desktop::PagesetHandle offered;
  desktop::PagesetHandle kept;
  desktop::VmarHandle cacheVmar;
  uintptr_t offeredAt = 0;
  uintptr_t keptAt = 0;

  auto built = makeFilledPageset(kCachePages, kPattern, &offered, &cacheVmar, &offeredAt);
  if (built == desktop::SystemCallError::kSuccess) {
    built = makeFilledPageset(kCachePages, kPattern, &kept, nullptr, &keptAt, cacheVmar);
  }
  if (built != desktop::SystemCallError::kSuccess) {
    debugf("  building the caches failed with %ld.\n", static_cast<long>(built));
    return 1;
  }

  long retained = 0;
  failures += desktop::base::pagesetSetVolatile(offered, 1, &retained) !=
              desktop::SystemCallError::kSuccess;
  failures += !retained;

  // Watching the level rather than asking for it. Bound before anything is pretended away, so that
  // the binding is in place for the first move and not made after it.
  constexpr uintptr_t kPressureKey = 0x9e55;
  desktop::PressureHandle pressure;
  desktop::PortHandle port;
  auto watching = desktop::base::systemPressureObject(&pressure);
  if (watching == desktop::SystemCallError::kSuccess) {
    watching = desktop::base::portCreate(&port);
  }
  if (watching == desktop::SystemCallError::kSuccess) {
    watching = desktop::base::objectWaitAsync(pressure, port, kPressureKey, 0);
  }
  if (watching != desktop::SystemCallError::kSuccess) {
    debugf("  watching memory pressure failed with %ld.\n", static_cast<long>(watching));
    return 1;
  }

  // Everything the level counts as available, so that whatever the thresholds are the machine is
  // below all of them. Asking for a shortage that lands exactly on one would be testing arithmetic
  // this has no business knowing; asking for all of it cannot land anywhere but the bottom.
  //
  // It also means the sweep skips compression, which it does below half its mark. That is the same
  // choice a real severe shortage gets, and compression has its own test in
  // kernel/memory/compress_test.cpp.
  auto shortage = before.freePages + before.cachedPages;
  uint64_t restored = 0;
  if (auto told = desktop::base::systemSimulateShortage(shortage, &restored);
      told != desktop::SystemCallError::kSuccess) {
    debugf("  simulating a shortage of %llu page(s) failed with %ld.\n",
           static_cast<unsigned long long>(shortage), static_cast<long>(told));
    return failures + 1;
  }
  failures += restored != 0;

  // The level moves on the same call, so this is already true; read rather than waited for, because
  // a wait here would pass whether or not it was.
  desktop::SystemMemoryInfo during = {};
  desktop::base::systemMemoryInfo(&during);
  auto highest = during.pressure;
  if (highest == desktop::MemoryPressure::kNormal) {
    debugf("  pretending %llu page(s) away left the level at normal.\n",
           static_cast<unsigned long long>(shortage));
    ++failures;
  }

  // And the sweep takes the offer. Repeating the current volatility state reports retention without
  // withdrawing the offer, which is how this asks without changing the answer.
  int sweeps = 0;
  for (; retained && (sweeps < kSweepAttempts); ++sweeps) {
    timespec pause = {0, kSweepPause};
    nanosleep(&pause, nullptr);
    failures += desktop::base::pagesetSetVolatile(offered, 1, &retained) !=
                desktop::SystemCallError::kSuccess;
  }

  if (retained) {
    debugf("  a volatile cache survived %d sweep(s) of simulated pressure.\n", sweeps);
    ++failures;
  }

  // Given back, whatever happened above. Leaving the machine pretending would leave every test
  // after this one running against a kernel that thinks it is out of memory.
  uint64_t stillPretending = 0;
  failures += desktop::base::systemSimulateShortage(0, &stillPretending) !=
              desktop::SystemCallError::kSuccess;
  failures += stillPretending != shortage;

  // And giving it back has to be noticed too, which is the looser threshold a level is left at
  // doing its job.
  desktop::MemoryPressure settled = highest;
  for (int attempt = 0; (attempt < kSweepAttempts) && (settled != desktop::MemoryPressure::kNormal);
       ++attempt) {
    desktop::SystemMemoryInfo now = {};
    if (desktop::base::systemMemoryInfo(&now) == desktop::SystemCallError::kSuccess) {
      settled = now.pressure;
    }
    if (settled != desktop::MemoryPressure::kNormal) {
      timespec pause = {0, kSweepPause};
      nanosleep(&pause, nullptr);
    }
  }

  if (settled != desktop::MemoryPressure::kNormal) {
    debugf("  pressure stayed at %d after the shortage was given back.\n",
           static_cast<int>(settled));
    ++failures;
  }

  // The offer taken back. Under the pressure above the system will have taken these pages, which is
  // what retained says and what nothing in the memory itself would have.
  failures += desktop::base::pagesetSetVolatile(offered, 0, &retained) !=
              desktop::SystemCallError::kSuccess;
  if (retained) {
    debugf("  a volatile cache survived memory pressure.\n");
    ++failures;
  }

  // And what a purged page reads as, which is a page of zeroes rather than a fault.
  auto offeredBytes = reinterpret_cast<const volatile char *>(offeredAt);
  size_t survivors = 0;
  for (size_t page = 0; page < kCachePages; ++page) {
    auto value = offeredBytes[page * kPageSize];
    survivors += value == kPattern;
    failures += value != 0;
  }

  // The one that was never offered is untouched, whatever the machine went through.
  auto keptBytes = reinterpret_cast<const volatile char *>(keptAt);
  for (size_t page = 0; page < kCachePages; ++page) {
    if (keptBytes[page * kPageSize] != kPattern) {
      debugf("  ordinary memory lost page %zu when the machine ran short.\n", page);
      ++failures;
      break;
    }
  }

  failures += desktop::base::vmarFree(cacheVmar, offeredAt, kCachePages * kPageSize) !=
              desktop::SystemCallError::kSuccess;
  failures += desktop::base::vmarFree(cacheVmar, keptAt, kCachePages * kPageSize) !=
              desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(cacheVmar) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(offered) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(kept) != desktop::SystemCallError::kSuccess;

  // And the watcher was told. The level moved at least twice -- up and back down -- and a binding
  // to a level object survives being fired, so there is a packet waiting whether or not this got
  // here before the second one.
  desktop::PortPacket moved{};
  size_t delivered = 1;
  if (auto told = desktop::base::portWait(port, &moved, &delivered, 0);
      told != desktop::SystemCallError::kSuccess) {
    debugf("  nothing was delivered for a pressure change: %ld.\n", static_cast<long>(told));
    ++failures;
  } else {
    failures += moved.key != kPressureKey;
  }

  failures += desktop::base::handleClose(port) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(pressure) != desktop::SystemCallError::kSuccess;

  desktop::base::logInfo(
      "Pretended %llu page(s) away against %llu free and %llu cached; %zu of %zu offered page(s) "
      "survived %d sweep(s), peak pressure %d.",
      static_cast<unsigned long long>(shortage), static_cast<unsigned long long>(before.freePages),
      static_cast<unsigned long long>(before.cachedPages), survivors, kCachePages, sweeps,
      static_cast<int>(highest));

  return failures;
}

// The copy-on-write half of useProcessMemoryInfo below, attempted once. Non-zero is how many of its
// checks failed, and `complain` is whether to say so: an attempt that is about to be retried has
// nothing to report.
//
// Its own function because it is retried. These are process-wide counts, and this process gives
// pages back for reasons that have nothing to do with the mapping under test -- deferred work from
// a mapping released earlier, an allocator returning what it no longer needs. One of those landing
// between two of the samples moves them by more than the sixty-four pages being measured, so a
// tolerance wide enough to absorb it would not be measuring anything. Throwing the attempt away
// keeps the check exact.
static int copyOnWriteCounts(size_t kPages, size_t kPageSize, bool complain) {
  int failures = 0;

  desktop::ProcessMemoryInfo baseline = {};
  if (desktop::base::processMemoryInfo(desktop::kCurrentProcess, &baseline) !=
      desktop::SystemCallError::kSuccess) {
    return 1;
  }

  // Copy-on-write, where a private copy replaces a page the mapping was only looking at. Both are
  // resident in this address space, so the count must not move when one becomes the other.
  desktop::PagesetHandle pageset;
  desktop::VmarHandle vmar;
  uintptr_t reserved = 0;

  auto prepared = desktop::base::pagesetCreate(kPages * kPageSize, &pageset);
  if (prepared == desktop::SystemCallError::kSuccess) {
    prepared = desktop::base::pagesetAlloc(pageset, 0, kPages * kPageSize);
  }
  if (prepared == desktop::SystemCallError::kSuccess) {
    prepared = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, kPages * kPageSize,
                                          &reserved, &vmar);
  }
  if (prepared != desktop::SystemCallError::kSuccess) {
    debugf("Preparing a copy-on-write mapping failed with %ld.\n", static_cast<long>(prepared));
    return failures + 1;
  }

  // Read-only, because that is what vmarAlloc turns copy-on-write; a writable window would be
  // refused rather than copied.
  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.size = kPages * kPageSize;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kRead);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = pageset;

  uintptr_t window = 0;
  failures += desktop::base::vmarMap(&request, &window) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::vmarAlloc(vmar, window, kPages * kPageSize,
                                       static_cast<long>(desktop::MemoryPermissions::kReadWrite),
                                       &window) != desktop::SystemCallError::kSuccess;

  // Reading shows the pageset's own pages, one resident page each.
  auto shown = reinterpret_cast<volatile char *>(window);
  for (size_t page = 0; page < kPages; ++page) {
    (void)shown[page * kPageSize];
  }

  desktop::ProcessMemoryInfo showing = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &showing);
  failures += showing.residentPages != baseline.residentPages + kPages;

  // Resident here and not this process's own: they are the pageset's pages, and ending this process
  // would give the machine back none of them. This is the whole of why the two counts are separate.
  if (showing.privatePages != baseline.privatePages) {
    if (complain)
      desktop::base::logError("Showing %zu pageset page(s) moved private pages from %llu to %llu.",
                              kPages, static_cast<unsigned long long>(baseline.privatePages),
                              static_cast<unsigned long long>(showing.privatePages));
    ++failures;
  }

  // Writing takes the copy. One page goes in as the other comes out, so nothing moves.
  for (size_t page = 0; page < kPages; ++page) {
    shown[page * kPageSize] = 2;
  }

  desktop::ProcessMemoryInfo copied = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &copied);
  if (copied.residentPages != showing.residentPages) {
    if (complain)
      desktop::base::logError("Copying %zu page(s) moved resident pages from %llu to %llu.", kPages,
                              static_cast<unsigned long long>(showing.residentPages),
                              static_cast<unsigned long long>(copied.residentPages));
    ++failures;
  }

  // And now they are this process's own, which is the other half of the same point: the copy is
  // memory ending this process would give back, where the page it replaced was not.
  if (copied.privatePages != showing.privatePages + kPages) {
    if (complain)
      desktop::base::logError("Copying %zu page(s) moved private pages from %llu to %llu.", kPages,
                              static_cast<unsigned long long>(showing.privatePages),
                              static_cast<unsigned long long>(copied.privatePages));
    ++failures;
  }

  failures += desktop::base::vmarFree(vmar, window, kPages * kPageSize) !=
              desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(vmar) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(pageset) != desktop::SystemCallError::kSuccess;

  desktop::ProcessMemoryInfo done = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &done);
  failures += done.residentPages != baseline.residentPages;
  failures += done.privatePages != baseline.privatePages;
  return failures;
}

// What a process is using, counted as its tables are built and taken down.
//
// The count is the address space's rather than the process's, so it follows the pages themselves:
// touching a page adds one, giving the range back takes it away again, and a copy-on-write page
// that replaces a shared one with a private copy moves nothing, because one went out as the other
// came in.
//
static int useProcessMemoryInfo() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 64;
  constexpr int kAnonymous = MAP_PRIVATE | MAP_ANONYMOUS;
  int failures = 0;

  desktop::ProcessMemoryInfo before = {};
  if (auto error = desktop::base::processMemoryInfo(desktop::kCurrentProcess, &before);
      error != desktop::SystemCallError::kSuccess) {
    debugf("processMemoryInfo failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  // A running process has memory and the tables to reach it, so neither can be zero. Some of what
  // it has is its own and some is the image it is shown, so the private count is neither zero nor
  // all of it.
  failures += !before.residentPages;
  failures += !before.tablePages;
  failures += !before.privatePages;
  failures += before.privatePages > before.residentPages;

  auto region = mmap(nullptr, kPages * kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0);
  if (region == MAP_FAILED) {
    debugf("Mapping %zu pages failed with %d.\n", kPages, errno);
    return 1;
  }

  // Nothing yet. The mapping claims the addresses and produces no page until one is touched, which
  // is the whole of what makes this system overcommit.
  desktop::ProcessMemoryInfo mapped = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &mapped);
  failures += mapped.residentPages != before.residentPages;

  auto bytes = static_cast<volatile char *>(region);
  for (size_t page = 0; page < kPages; ++page) {
    bytes[page * kPageSize] = 1;
  }

  desktop::ProcessMemoryInfo touched = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &touched);
  failures += touched.residentPages != before.residentPages + kPages;
  failures += touched.tablePages < before.tablePages;

  // Memory this process produced, so every page of it is its own.
  failures += touched.privatePages != before.privatePages + kPages;

  failures += munmap(region, kPages * kPageSize) != 0;

  // And exactly back. The tables stay: they are the address space's own and are given back only
  // when it is, so that the next mapping near these addresses reuses them.
  desktop::ProcessMemoryInfo released = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &released);
  failures += released.residentPages != before.residentPages;
  failures += released.tablePages != touched.tablePages;
  failures += released.privatePages != before.privatePages;

  if (failures) {
    desktop::base::logError("Resident pages ran %llu, %llu, %llu, %llu across %zu page(s).",
                            static_cast<unsigned long long>(before.residentPages),
                            static_cast<unsigned long long>(mapped.residentPages),
                            static_cast<unsigned long long>(touched.residentPages),
                            static_cast<unsigned long long>(released.residentPages), kPages);
  }

  // Retried, for the reason copyOnWriteCounts gives. Only a run in which every attempt saw the
  // process move pages underneath it is a failure.
  constexpr unsigned kAttempts = 4;
  int copied = 0;
  for (unsigned attempt = 0; attempt < kAttempts; ++attempt) {
    copied = copyOnWriteCounts(kPages, kPageSize, attempt + 1 == kAttempts);
    if (!copied) {
      break;
    }
  }

  failures += copied;

  // A handle has to carry kObserve to be asked, and a bad out pointer is refused before anything is
  // resolved through it.
  failures += desktop::base::processMemoryInfo(desktop::kCurrentProcess, nullptr) !=
              desktop::SystemCallError::kAccess;

  return failures;
}

// This process's counters through both processList and processMemoryInfo, compared once. Non-zero
// is how many of the three comparisons failed, and `complain` whether to say so.
//
// Retried by its caller, for the reason copyOnWriteCounts is retried: the two calls read a moment
// apart, and what moves in between is not only this thread. A pager collecting pages of a pageset
// mapped into this address space takes them back whenever it is scheduled to, which shifts these
// counters by far more than two reads a moment apart should have to allow for. The slack stays
// small and the attempt is thrown away instead, because widening it is giving up the thing under
// test -- that these are two ways of reaching one set of counters rather than two answers.
static int processListCounters(uint64_t id, bool complain) {
  constexpr size_t kBatch = desktop::kMaxProcessListBatch;

  desktop::ProcessListEntry self = {};
  auto found = false;
  uint64_t after = 0;

  for (;;) {
    desktop::ProcessListEntry entries[kBatch];
    size_t reported = 0;

    if (desktop::base::processList(after, entries, kBatch, &reported) !=
        desktop::SystemCallError::kSuccess) {
      return 1;
    }

    for (size_t index = 0; index < reported; ++index) {
      if (entries[index].id == id) {
        self = entries[index];
        found = true;
      }
    }

    if (reported < kBatch) {
      break;
    }

    after = entries[reported - 1].id + 1;
  }

  if (!found) {
    if (complain) {
      desktop::base::logError("This process, %llu, is not in its own process list.",
                              static_cast<unsigned long long>(id));
    }
    return 1;
  }

  desktop::ProcessMemoryInfo mine = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &mine);

  constexpr uint64_t kSlack = 16;
  auto near = [](uint64_t left, uint64_t right, uint64_t slack) {
    return (left > right) ? ((left - right) <= slack) : ((right - left) <= slack);
  };

  int failures = 0;
  failures += !near(self.residentPages, mine.residentPages, kSlack);
  failures += !near(self.privatePages, mine.privatePages, kSlack);
  failures += !near(self.tablePages, mine.tablePages, kSlack);

  if (failures && complain) {
    desktop::base::logError(
        "Listing said %llu resident, %llu private, %llu table; asking said %llu, %llu, %llu.",
        static_cast<unsigned long long>(self.residentPages),
        static_cast<unsigned long long>(self.privatePages),
        static_cast<unsigned long long>(self.tablePages),
        static_cast<unsigned long long>(mine.residentPages),
        static_cast<unsigned long long>(mine.privatePages),
        static_cast<unsigned long long>(mine.tablePages));
  }

  return failures;
}

// Reads every process on the machine, in batches, and cross-checks what it says about this one.
//
// The claim under test is that this and processMemoryInfo are two ways of reaching one set of
// counters rather than two answers. So the interesting assertions are the ones that compare the
// two, and the ones that check the walk resumes where it said it would.
static int useProcessList() {
  constexpr size_t kBatch = desktop::kMaxProcessListBatch;
  int failures = 0;

  std::vector<desktop::ProcessListEntry> all;
  uint64_t after = 0;
  for (;;) {
    desktop::ProcessListEntry entries[kBatch];
    size_t reported = 0;

    if (auto error = desktop::base::processList(after, entries, kBatch, &reported);
        error != desktop::SystemCallError::kSuccess) {
      debugf("processList failed with %d.\n", static_cast<int>(error));
      return 1;
    }

    for (size_t index = 0; index < reported; ++index) {
      all.push_back(entries[index]);
    }

    if (reported < kBatch) {
      break;
    }

    after = entries[reported - 1].id + 1;
  }

  // A machine running this test has a kernel, a Loader, a namespace and a good deal else.
  failures += all.size() < 4;

  // Ascending, each identity once. This is what makes resuming from one of them well defined.
  for (size_t index = 1; index < all.size(); ++index) {
    failures += all[index].id <= all[index - 1].id;
  }

  // The kernel is first and is identity zero, and it is not on the live list -- so its being here
  // at all is what says the walk does not simply report that list.
  failures += all.empty() || all.front().id || !all.front().system;

  uint64_t id = 0;
  uint64_t parentId = 0;
  desktop::base::processGetIds(desktop::kCurrentProcess, &id, &parentId);

  const desktop::ProcessListEntry *self = nullptr;
  size_t named = 0;
  for (const auto &entry : all) {
    if (entry.id == id) {
      self = &entry;
    }

    std::string name(entry.name, entry.nameLength);
    if ((name == "Loader") || (name == "Vfs") || (name == "Logger")) {
      ++named;
    }
  }

  if (!self) {
    desktop::base::logError("This process, %llu, is not in its own process list.",
                            static_cast<unsigned long long>(id));
    return failures + 1;
  }

  failures += self->parentId != parentId;
  failures += !self->threadCount;
  failures += self->state != desktop::ProcessListState::kRunning;
  failures += self->system;
  failures += !self->nameLength;
  failures += named != 3;

  // The same counters through the other call, retried for the reason processListCounters gives.
  constexpr unsigned kCounterAttempts = 4;
  int counters = 0;
  for (unsigned attempt = 0; attempt < kCounterAttempts; ++attempt) {
    counters = processListCounters(id, attempt + 1 == kCounterAttempts);
    if (!counters) {
      break;
    }
  }

  failures += counters;

  // One at a time reaches the same set. A process could start or end while this runs, so the
  // identities it finds are compared as a subset rather than for equality -- what is being tested
  // is that the cursor advances and repeats nothing, not that the machine held still.
  std::vector<uint64_t> paged;
  after = 0;
  for (;;) {
    desktop::ProcessListEntry one = {};
    size_t reported = 0;

    if (desktop::base::processList(after, &one, 1, &reported) !=
        desktop::SystemCallError::kSuccess) {
      ++failures;
      break;
    }

    if (!reported) {
      break;
    }

    paged.push_back(one.id);
    after = one.id + 1;
  }

  failures += paged.empty() || paged.front();
  for (size_t index = 1; index < paged.size(); ++index) {
    failures += paged[index] <= paged[index - 1];
  }

  // Every process the batched walk found and that is still running has to have been found by the
  // single-entry walk as well.
  for (const auto &entry : all) {
    if (entry.state != desktop::ProcessListState::kRunning) {
      continue;
    }

    if (std::find(paged.begin(), paged.end(), entry.id) == paged.end()) {
      failures += (entry.id == id);
    }
  }

  // What the call refuses. A batch of nothing and a batch past the bound are both kInvalid, and a
  // buffer the caller does not own is kAccess -- checked before anything is walked, so a refused
  // call has written nothing.
  desktop::ProcessListEntry scratch[kBatch];
  size_t reported = 1;
  failures +=
      desktop::base::processList(0, scratch, 0, &reported) != desktop::SystemCallError::kInvalid;
  failures += desktop::base::processList(0, scratch, kBatch + 1, &reported) !=
              desktop::SystemCallError::kInvalid;
  failures +=
      desktop::base::processList(0, nullptr, 1, &reported) != desktop::SystemCallError::kAccess;
  failures +=
      desktop::base::processList(0, scratch, 1, nullptr) != desktop::SystemCallError::kAccess;

  // An identity past everything on the machine is an empty answer rather than a failure, which is
  // what a caller resuming from the end of the list gets.
  reported = 1;
  failures += desktop::base::processList(all.back().id + 1000, scratch, kBatch, &reported) !=
              desktop::SystemCallError::kSuccess;
  failures += reported != 0;

  return failures;
}

// Microseconds between two readings of the monotonic clock.
static uint64_t sinceMicroseconds(const timespec &from, const timespec &to) {
  auto seconds = static_cast<uint64_t>(to.tv_sec - from.tv_sec);
  auto nanoseconds = static_cast<int64_t>(to.tv_nsec) - static_cast<int64_t>(from.tv_nsec);
  return (seconds * 1000000) + static_cast<uint64_t>(nanoseconds / 1000);
}

// What a process has had a processor for, including the quantum it is in the middle of.
//
// The correction is the whole point of this being a helper. Time is charged where a thread gives a
// processor up, so a program alone on a machine with nothing to preempt it is charged nothing at
// all however long it runs -- and reading the charged total on its own would say so.
static uint64_t chargedMicroseconds(uint64_t id, uint64_t &uptime, int &failures) {
  constexpr size_t kBatch = desktop::kMaxProcessListBatch;
  uint64_t charged = 0;
  bool found = false;
  uint64_t after = 0;

  for (;;) {
    desktop::ProcessListEntry entries[kBatch];
    size_t reported = 0;

    if (auto error = desktop::base::processList(after, entries, kBatch, &reported);
        error != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("useProcessorTime: listing processes failed with %ld.",
                              static_cast<long>(error));
      ++failures;
      return 0;
    }

    for (size_t index = 0; index < reported; ++index) {
      if (entries[index].id == id) {
        charged = entries[index].processorMicroseconds;
        found = true;
      }
    }

    if (reported < kBatch) {
      break;
    }

    after = entries[reported - 1].id + 1;
  }

  if (!found) {
    desktop::base::logError("useProcessorTime: process %llu was not in the process list.",
                            static_cast<unsigned long long>(id));
    ++failures;
  }

  desktop::SystemProcessorInfo processors[desktop::kMaxProcessorInfoCount];
  size_t count = 0;
  if (auto error = desktop::base::systemProcessorInfo(processors, desktop::kMaxProcessorInfoCount,
                                                      &uptime, &count);
      error != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("useProcessorTime: reading the processors failed with %ld.",
                            static_cast<long>(error));
    ++failures;
    return charged;
  }

  for (size_t index = 0; index < count; ++index) {
    if ((processors[index].runningProcessId == id) && (uptime > processors[index].quantumStart)) {
      charged += uptime - processors[index].quantumStart;
    }
  }

  return charged;
}

static int useProcessorTime() {
  constexpr uint64_t kSpin = 200000;
  int failures = 0;

  // Every check below says what it was when it fails. There are a dozen of them sharing one
  // counter, and the one line this used to print carried neither the check nor its numbers, so an
  // intermittent failure here said only that something in a page of assertions had gone wrong. See
  // README.md on what a failing suite owes its reader.
  auto check = [&failures](bool held, const char *what, unsigned long long left,
                           unsigned long long right) {
    if (!held) {
      ++failures;
      desktop::base::logError("useProcessorTime: %s (%llu against %llu).", what, left, right);
    }
    return held;
  };

  desktop::SystemProcessorInfo processors[desktop::kMaxProcessorInfoCount];
  uint64_t uptime = 0;
  size_t count = 0;

  if (auto error = desktop::base::systemProcessorInfo(processors, desktop::kMaxProcessorInfoCount,
                                                      &uptime, &count);
      error != desktop::SystemCallError::kSuccess) {
    debugf("systemProcessorInfo failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  check(count, "no processors were reported", count, 0);
  check(uptime, "the machine reported no uptime", uptime, 0);

  for (size_t index = 0; index < count; ++index) {
    check(processors[index].number == index, "a processor is numbered out of order",
          processors[index].number, index);

    // Nothing can have spent more time than the machine has been running, and no quantum can have
    // begun after the moment the uptime was read. The uptime is read after the processors are, and
    // a start later than it is clamped to it, so both are guarantees rather than near-certainties;
    // see systemProcessorInfo.
    check(processors[index].idleMicroseconds <= uptime, "a processor idled longer than the uptime",
          processors[index].idleMicroseconds, uptime);
    check(processors[index].quantumStart <= uptime, "a quantum began after the uptime was read",
          processors[index].quantumStart, uptime);
  }

  // Time moves, and no counter goes backwards.
  desktop::SystemProcessorInfo again[desktop::kMaxProcessorInfoCount];
  uint64_t later = 0;
  size_t againCount = 0;
  desktop::base::systemProcessorInfo(again, desktop::kMaxProcessorInfoCount, &later, &againCount);

  check(later > uptime, "the uptime did not move between two calls", later, uptime);
  check(againCount == count, "the processor count changed between two calls", againCount, count);
  for (size_t index = 0; (index < count) && (index < againCount); ++index) {
    check(again[index].idleMicroseconds >= processors[index].idleMicroseconds,
          "a processor's idle time went backwards", again[index].idleMicroseconds,
          processors[index].idleMicroseconds);
  }

  uint64_t id = 0;
  uint64_t parentId = 0;
  desktop::base::processGetIds(desktop::kCurrentProcess, &id, &parentId);

  // A compute-bound stretch, measured both ways. This is the assertion the whole phase turns on:
  // with nothing else runnable this thread is never preempted, so it is never charged, and only
  // the in-flight correction makes the answer anything but zero.
  timespec begin = {};
  timespec end = {};
  if (clock_gettime(CLOCK_MONOTONIC, &begin)) {
    debugf("clock_gettime(CLOCK_MONOTONIC) failed with %d.\n", errno);
    return failures + 1;
  }

  auto before = chargedMicroseconds(id, uptime, failures);

  volatile uint64_t sink = 0;
  end = begin;
  while (sinceMicroseconds(begin, end) < kSpin) {
    for (int turn = 0; turn < 20000; ++turn) {
      sink = sink + static_cast<uint64_t>(turn);
    }

    clock_gettime(CLOCK_MONOTONIC, &end);
  }

  auto after = chargedMicroseconds(id, uptime, failures);
  auto wall = sinceMicroseconds(begin, end);
  auto spent = (after > before) ? (after - before) : 0;

  // Most of the wall time, because the loop above asks for a processor and nothing else here is
  // asking. Half is a wide margin against a machine that was busy with something of its own.
  check(spent >= (wall / 2), "the spin was charged less than half its wall time", spent, wall);

  // And not more than the machine had to give. One processor's worth of slack, because the two
  // readings that bracket this are taken a little outside the loop.
  check(spent <= ((wall * count) + kSpin), "the spin was charged more than the machine had to give",
        spent, (wall * count) + kSpin);

  if (failures) {
    desktop::base::logError(
        "Process %llu was charged %llu of %llu microsecond(s) across %zu processor(s).",
        static_cast<unsigned long long>(id), static_cast<unsigned long long>(spent),
        static_cast<unsigned long long>(wall), count);
  }

  // What the call refuses.
  size_t reported = 1;
  check(desktop::base::systemProcessorInfo(processors, 0, &uptime, &reported) ==
            desktop::SystemCallError::kInvalid,
        "asking about no processors was not refused", 0, 0);
  check(desktop::base::systemProcessorInfo(processors, desktop::kMaxProcessorInfoCount + 1, &uptime,
                                           &reported) == desktop::SystemCallError::kInvalid,
        "asking about more processors than the limit was not refused",
        desktop::kMaxProcessorInfoCount + 1, desktop::kMaxProcessorInfoCount);
  check(desktop::base::systemProcessorInfo(nullptr, 1, &uptime, &reported) ==
            desktop::SystemCallError::kAccess,
        "a null entry buffer was not refused", 0, 0);
  check(desktop::base::systemProcessorInfo(processors, 1, nullptr, &reported) ==
            desktop::SystemCallError::kAccess,
        "a null uptime was not refused", 0, 0);

  return failures;
}

// The page allocator's own accounting, which has an exact invariant nothing else here has.
//
// For each region, the free blocks of each order add up -- weighted by the size of that order -- to
// exactly the pages that region has free. That is the same relation the kernel's own self test
// compares, reachable from user mode and true in a production build.
static int useAllocatorInfo() {
  int failures = 0;

  desktop::SystemRegionInfo regions[desktop::kMaxRegionInfoCount];
  size_t count = 0;

  if (auto error = desktop::base::systemRegionInfo(regions, desktop::kMaxRegionInfoCount, &count);
      error != desktop::SystemCallError::kSuccess) {
    debugf("systemRegionInfo failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  failures += !count;

  uint64_t freeAcrossRegions = 0;
  uint64_t totalAcrossRegions = 0;

  for (size_t index = 0; index < count; ++index) {
    const auto &region = regions[index];

    failures += !region.pages;
    failures += region.freePages > region.pages;
    failures += region.reservedPages > region.pages;

    // The invariant. A block of order N is 2^N pages, and every free page is in exactly one block.
    uint64_t fromBlocks = 0;
    for (unsigned order = 0; order < desktop::kAllocatorOrderCount; ++order) {
      fromBlocks += uint64_t{region.freeBlocks[order]} << order;
    }

    if (fromBlocks != region.freePages) {
      desktop::base::logError("Region %zu says %llu page(s) free but its blocks add up to %llu.",
                              index, static_cast<unsigned long long>(region.freePages),
                              static_cast<unsigned long long>(fromBlocks));
      ++failures;
    }

    freeAcrossRegions += region.freePages;
    totalAcrossRegions += region.pages;
  }

  // Ascending and non-overlapping, which is what makes findRegion's arithmetic sound.
  for (size_t index = 1; index < count; ++index) {
    failures += regions[index].base <= regions[index - 1].base;
    failures += regions[index - 1].base + (regions[index - 1].pages * 0x1000) > regions[index].base;
  }

  desktop::SystemMemoryInfo memory = {};
  desktop::base::systemMemoryInfo(&memory);

  // The regions are the page database, so their total is the machine's total exactly.
  failures += totalAcrossRegions != memory.totalPages;

  desktop::SystemPoolInfo pool = {};
  if (auto error = desktop::base::systemPoolInfo(&pool);
      error != desktop::SystemCallError::kSuccess) {
    debugf("systemPoolInfo failed with %d.\n", static_cast<int>(error));
    return failures + 1;
  }

  failures += !pool.pages;
  failures += pool.freePages > pool.pages;
  failures += !pool.base;

  uint64_t fromPoolBlocks = 0;
  for (unsigned order = 0; order < desktop::kPoolOrderCount; ++order) {
    fromPoolBlocks += uint64_t{pool.freeBlocks[order]} << order;
  }
  failures += fromPoolBlocks != pool.freePages;

  // The free count and the sum over regions differ by exactly what the processors have parked.
  //
  // Both are read a moment apart on a running machine, so this is checked as a bound rather than
  // an equality -- but it is the bound that says the magazine figure means what it claims: without
  // it, the two numbers would differ by an amount nothing accounts for.
  auto parked = pool.magazinePages;
  auto spread = (freeAcrossRegions > memory.freePages) ? (freeAcrossRegions - memory.freePages)
                                                       : (memory.freePages - freeAcrossRegions);
  constexpr uint64_t kSlack = 4096;
  failures += spread > (parked + kSlack);

  if (failures) {
    desktop::base::logError("Regions hold %llu free of %llu, memory says %llu free, %llu parked.",
                            static_cast<unsigned long long>(freeAcrossRegions),
                            static_cast<unsigned long long>(totalAcrossRegions),
                            static_cast<unsigned long long>(memory.freePages),
                            static_cast<unsigned long long>(parked));
  }

  // What the calls refuse.
  size_t reported = 1;
  failures +=
      desktop::base::systemRegionInfo(regions, 0, &reported) != desktop::SystemCallError::kInvalid;
  failures += desktop::base::systemRegionInfo(regions, desktop::kMaxRegionInfoCount + 1,
                                              &reported) != desktop::SystemCallError::kInvalid;
  failures +=
      desktop::base::systemRegionInfo(nullptr, 1, &reported) != desktop::SystemCallError::kAccess;
  failures += desktop::base::systemPoolInfo(nullptr) != desktop::SystemCallError::kAccess;

  return failures;
}

static int mapAnonymousMemory() {
  constexpr size_t kPageSize = 0x1000;
  constexpr int kAnonymous = MAP_PRIVATE | MAP_ANONYMOUS;
  int failures = 0;

  auto writable =
      static_cast<char *>(mmap(nullptr, kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0));
  if (writable == MAP_FAILED) {
    debugf("Mapping read/write anonymous memory failed with %d.\n", errno);
    return 1;
  }
  strcpy(writable, "Written through anonymous mmap.");

  // mprotect is the C library path to the same protection operation. No access has to refuse both
  // directions through a system call, and restoring the mapping has to uncover the same bytes.
  failures += mprotect(writable, kPageSize, PROT_NONE) != 0;
  const char protectedOutput[] = "A write into protected mmap memory must fail.\n";
  size_t accessed = 0;
  auto refusedRead = desktop::base::debugWrite(writable, 1, &accessed);
  auto refusedProtectedWrite = desktop::base::debugWrite(
      protectedOutput, sizeof(protectedOutput) - 1, reinterpret_cast<size_t *>(writable));
  failures += refusedRead != desktop::SystemCallError::kAccess;
  failures += refusedProtectedWrite != desktop::SystemCallError::kAccess;
  failures += mprotect(writable, kPageSize, PROT_READ | PROT_WRITE) != 0;
  failures += strcmp(writable, "Written through anonymous mmap.") != 0;

  // An invalid request must neither change the mapping nor lose its contents.
  errno = 0;
  failures += mprotect(writable, kPageSize, PROT_WRITE) != -1 || errno != EINVAL;
  failures += strcmp(writable, "Written through anonymous mmap.") != 0;
  failures += munmap(writable, kPageSize) != 0;

  auto readOnly = mmap(nullptr, kPageSize, PROT_READ, kAnonymous, -1, 0);
  if (readOnly == MAP_FAILED) {
    debugf("Mapping read-only anonymous memory failed with %d.\n", errno);
    return 1;
  }
  const char output[] = "A write into read-only mmap memory must fail.\n";
  auto refusedWrite =
      desktop::base::debugWrite(output, sizeof(output) - 1, static_cast<size_t *>(readOnly));
  failures += refusedWrite != desktop::SystemCallError::kAccess;
  failures += munmap(readOnly, kPageSize) != 0;

  // Reserve three inaccessible pages and replace only the middle one. The two guard pages remain
  // claimed and inaccessible while MAP_FIXED creates a fresh read/write mapping between them.
  auto guarded = static_cast<char *>(mmap(nullptr, 3 * kPageSize, PROT_NONE, kAnonymous, -1, 0));
  if (guarded == MAP_FAILED) {
    debugf("Mapping inaccessible anonymous memory failed with %d.\n", errno);
    return 1;
  }

  auto middle = static_cast<char *>(
      mmap(guarded + kPageSize, kPageSize, PROT_READ | PROT_WRITE, kAnonymous | MAP_FIXED, -1, 0));
  if (middle == MAP_FAILED) {
    debugf("Replacing the middle of an inaccessible mapping failed with %d.\n", errno);
    munmap(guarded, 3 * kPageSize);
    return 1;
  }
  failures += middle != guarded + kPageSize;
  strcpy(middle, "Accessible between two guards.");

  size_t read = 0;
  auto firstGuard = desktop::base::debugWrite(guarded, 1, &read);
  auto lastGuard = desktop::base::debugWrite(guarded + 2 * kPageSize, 1, &read);
  failures += firstGuard != desktop::SystemCallError::kAccess;
  failures += lastGuard != desktop::SystemCallError::kAccess;
  failures += strcmp(middle, "Accessible between two guards.") != 0;
  failures += munmap(guarded, 3 * kPageSize) != 0;

  // Protection is checked before MAP_FIXED releases anything. A rejected write-only request must
  // leave the mapping and its contents untouched.
  auto preserved =
      static_cast<char *>(mmap(nullptr, kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0));
  if (preserved == MAP_FAILED) {
    return failures + 1;
  }
  strcpy(preserved, "Preserved after an invalid replacement.");
  errno = 0;
  auto invalidFixed = mmap(preserved, kPageSize, PROT_WRITE, kAnonymous | MAP_FIXED, -1, 0);
  failures += invalidFixed != MAP_FAILED || errno != EINVAL;
  failures += strcmp(preserved, "Preserved after an invalid replacement.") != 0;
  failures += munmap(preserved, kPageSize) != 0;

  // Every combination not represented by MemoryPermissions is rejected rather than silently
  // granting read access, including execute-only and unknown bits.
  constexpr int kInvalidProtections[] = {PROT_WRITE, PROT_EXEC, PROT_WRITE | PROT_EXEC, 8};
  for (auto protection : kInvalidProtections) {
    errno = 0;
    auto invalid = mmap(nullptr, kPageSize, protection, kAnonymous, -1, 0);
    failures += invalid != MAP_FAILED || errno != EINVAL;
    if (invalid != MAP_FAILED) {
      munmap(invalid, kPageSize);
    }
  }

  // A non-fixed hint remains a preference. This one is outside the process VMAR, so a successful
  // mapping must have fallen back to an address chosen by the kernel.
  auto hinted = mmap(reinterpret_cast<void *>(kPageSize), kPageSize, PROT_READ | PROT_EXEC,
                     kAnonymous, -1, 0);
  failures += hinted == MAP_FAILED || hinted == reinterpret_cast<void *>(kPageSize);
  if (hinted != MAP_FAILED) {
    failures += munmap(hinted, kPageSize) != 0;
  }

  debugf("Anonymous mmap protection and replacement checks: %s.\n", failures ? "failed" : "passed");
  return failures;
}

// Exercises changing the protection of existing memory. A protection is both a live page-table
// property and a promise bounded by the mapping that created it: removing access must preserve the
// pages, restoring access must not exceed that original promise, and a range that cannot be changed
// in full must not be changed at all.
static int protectMemory() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kReservationSize = 8 * kPageSize;

  auto expect = [](const char *operation, desktop::SystemCallError actual,
                   desktop::SystemCallError expected) {
    debugf("%s: %ld (expected %ld).\n", operation, static_cast<long>(actual),
           static_cast<long>(expected));
    return actual == expected;
  };

  uintptr_t reserved = 0;
  desktop::VmarHandle vmar;
  auto error =
      desktop::base::vmarReserve(desktop::kCurrentAddressSpace, kReservationSize, &reserved, &vmar);
  if (!expect("Reserving memory to protect", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  uintptr_t allocated = 0;
  error = desktop::base::vmarAlloc(vmar, reserved, 4 * kPageSize,
                                   static_cast<long>(desktop::MemoryPermissions::kReadWrite),
                                   &allocated);
  if (!expect("Allocating memory to protect", error, desktop::SystemCallError::kSuccess) ||
      allocated != reserved) {
    return 1;
  }

  auto first = reinterpret_cast<char *>(allocated);
  auto second = reinterpret_cast<size_t *>(allocated + kPageSize);
  auto third = reinterpret_cast<unsigned char *>(allocated + 2 * kPageSize);
  auto fourth = reinterpret_cast<size_t *>(allocated + 3 * kPageSize);
  strcpy(first, "Protection keeps this string.\n");
  *second = 0x12345678;
  *fourth = 0x87654321;

  error = desktop::base::vmarProtect(vmar, allocated + kPageSize, 1,
                                     static_cast<long>(desktop::MemoryPermissions::kRead));
  if (!expect("Making one page read-only", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  const char output[] = "A kernel write after restoring protection.\n";
  error = desktop::base::debugWrite(output, sizeof(output) - 1, second);
  if (!expect("Writing through a read-only out parameter", error,
              desktop::SystemCallError::kAccess) ||
      *second != 0x12345678) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated + kPageSize, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kReadWrite));
  if (!expect("Restoring write access", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::debugWrite(output, sizeof(output) - 1, second);
  if (!expect("Writing through the restored out parameter", error,
              desktop::SystemCallError::kSuccess) ||
      *second != sizeof(output) - 1) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kNoAccess));
  if (!expect("Removing all access", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  size_t written = 0;
  error = desktop::base::debugWrite(first, strlen("Protection keeps this string.\n"), &written);
  if (!expect("Reading no-access memory", error, desktop::SystemCallError::kAccess)) {
    return 1;
  }

  error =
      desktop::base::debugWrite(output, sizeof(output) - 1, reinterpret_cast<size_t *>(allocated));
  if (!expect("Writing no-access memory", error, desktop::SystemCallError::kAccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kRead));
  if (!expect("Restoring read access", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::debugWrite(first, strlen("Protection keeps this string.\n"), &written);
  if (!expect("Reading restored memory", error, desktop::SystemCallError::kSuccess) ||
      strcmp(first, "Protection keeps this string.\n") != 0) {
    return 1;
  }

  // The preceding calls split one allocation into adjacent spans with different protections. One
  // request across both must still be one operation, including when it restores them together.
  error = desktop::base::vmarProtect(vmar, allocated, 2 * kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kNoAccess));
  if (!expect("Protecting adjacent mapping spans", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated, 2 * kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kReadWrite));
  if (!expect("Restoring adjacent mapping spans", error, desktop::SystemCallError::kSuccess) ||
      strcmp(first, "Protection keeps this string.\n") != 0) {
    return 1;
  }

  // A page with no PTE yet remains demand-paged while inaccessible. Restoring it must produce the
  // same fresh zero page its first access would otherwise have produced.
  error = desktop::base::vmarProtect(vmar, allocated + 2 * kPageSize, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kNoAccess));
  if (!expect("Protecting an untouched page", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated + 2 * kPageSize, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kReadWrite));
  if (!expect("Restoring an untouched page", error, desktop::SystemCallError::kSuccess) || *third) {
    return 1;
  }

  // The fifth page is a hole. The fourth is mapped, but it must remain writable when a request
  // covering both is rejected.
  error = desktop::base::vmarProtect(vmar, allocated + 3 * kPageSize, 2 * kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kRead));
  if (!expect("Protecting across a hole", error, desktop::SystemCallError::kNotFound)) {
    return 1;
  }

  error = desktop::base::debugWrite(output, sizeof(output) - 1, fourth);
  if (!expect("Writing the unchanged prefix after failure", error,
              desktop::SystemCallError::kSuccess) ||
      *fourth != sizeof(output) - 1) {
    return 1;
  }

  desktop::PagesetHandle pageset;
  error = desktop::base::pagesetCreate(kPageSize, &pageset);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::pagesetAlloc(pageset, 0, kPageSize);
  }

  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.requestedStart = allocated + 5 * kPageSize;
  request.size = kPageSize;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kRead);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = pageset;

  uintptr_t readOnly = 0;
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::vmarMap(&request, &readOnly);
  }

  if (!expect("Mapping memory with a read-only ceiling", error,
              desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, readOnly, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kReadWrite));
  if (!expect("Exceeding the original mapping protection", error,
              desktop::SystemCallError::kAccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, readOnly, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kNoAccess));
  if (!expect("Removing access from a read-only mapping", error,
              desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, readOnly, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kRead));
  if (!expect("Restoring the read-only mapping", error, desktop::SystemCallError::kSuccess) ||
      *reinterpret_cast<unsigned char *>(readOnly)) {
    return 1;
  }

  desktop::VmarHandle reader;
  error = desktop::base::handleDuplicate(vmar, desktop::VmarRights::kRead, &reader);
  if (!expect("Duplicating a read-only VMAR handle", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(reader, allocated, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kReadWrite));
  if (!expect("Exceeding the VMAR handle rights", error, desktop::SystemCallError::kAccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(reader, allocated, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kRead));
  if (!expect("Protecting through a read-only VMAR handle", error,
              desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kReadWrite));
  if (!expect("Restoring through the full-rights VMAR handle", error,
              desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  if (!expect("Protecting zero bytes",
              desktop::base::vmarProtect(vmar, allocated, 0,
                                         static_cast<long>(desktop::MemoryPermissions::kRead)),
              desktop::SystemCallError::kInvalid) ||
      !expect("Protecting from an unaligned address",
              desktop::base::vmarProtect(vmar, allocated + 1, kPageSize,
                                         static_cast<long>(desktop::MemoryPermissions::kRead)),
              desktop::SystemCallError::kInvalid) ||
      !expect("Protecting outside the VMAR",
              desktop::base::vmarProtect(vmar, reserved + kReservationSize, kPageSize,
                                         static_cast<long>(desktop::MemoryPermissions::kRead)),
              desktop::SystemCallError::kOutOfBounds) ||
      !expect("Using an invalid protection",
              desktop::base::vmarProtect(vmar, allocated, kPageSize, -1),
              desktop::SystemCallError::kInvalid) ||
      !expect("Using a VMAR handle named nothing",
              desktop::base::vmarProtect(desktop::VmarHandle(0), allocated, kPageSize,
                                         static_cast<long>(desktop::MemoryPermissions::kRead)),
              desktop::SystemCallError::kBadFile)) {
    return 1;
  }

  // Leave one resident page protected while closing the VMAR, exercising the ownership path that
  // frees an inaccessible page without first making it present again.
  error = desktop::base::vmarProtect(vmar, allocated + 2 * kPageSize, kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kNoAccess));
  if (!expect("Leaving a resident page inaccessible", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  debugf("Closing protected memory: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(reader)),
         static_cast<long>(desktop::base::handleClose(pageset)),
         static_cast<long>(desktop::base::handleClose(vmar)));
  return 0;
}

// Exercises mapping a pageset, which is the first memory in this system that is not one process's
// own private pages at one address.
//
// Three things are worth watching for, and none of them can be shown by a call's result. The same
// pageset mapped twice is the same memory, so a write through one mapping is readable through the
// other. Releasing a mapping takes the mapping and leaves the memory, so the pages are still there
// through whatever else shows them. And a pageset outlives the handle it was made with for as long
// as anything maps it, so closing that handle mid-way changes nothing that follows.
static int mapPageset() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 4;
  constexpr size_t kExtent = kPages * kPageSize;

  desktop::PagesetHandle pageset;
  auto error = desktop::base::pagesetCreate(kExtent, &pageset);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::pagesetAlloc(pageset, 0, kExtent);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Preparing a pageset to map failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Somewhere to show it. A reservation of this process's own, large enough for several mappings of
  // the pageset at once.
  uintptr_t reserved = 0;
  desktop::VmarHandle vmar;
  error =
      desktop::base::vmarReserve(desktop::kCurrentAddressSpace, 64 * kPageSize, &reserved, &vmar);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Reserving somewhere to map it failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.size = kExtent;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kReadWrite);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = pageset;

  uintptr_t first = 0;
  error = desktop::base::vmarMap(&request, &first);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("vmarMap failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Nothing is behind these addresses yet. The read is the demand path running through a pageset
  // rather than through the reservation, and it has to see zeroes for the same reason anonymous
  // memory does.
  auto memory = reinterpret_cast<char *>(first);
  debugf("Mapped the pageset at %p, which reads as %u before anything writes to it.\n",
         reinterpret_cast<void *>(first), static_cast<unsigned char>(memory[0]));

  strcpy(memory, "Written through the first mapping.");

  // The same pageset again, elsewhere in the same reservation. The kernel chooses the address, and
  // what turns up there is not a copy: the pages are the pageset's and both mappings show them.
  uintptr_t second = 0;
  error = desktop::base::vmarMap(&request, &second);
  debugf("Mapped it again at %p: %ld, and it says \"%s\".\n", reinterpret_cast<void *>(second),
         static_cast<long>(error), reinterpret_cast<char *>(second));

  // A window onto part of it: the last two pages and nothing else. Writing two pages into the first
  // mapping and reading the window's own first byte is what says the offset arithmetic is right.
  strcpy(memory + 2 * kPageSize, "Written two pages in.");

  auto window = request;
  window.pagesetOffset = 2 * kPageSize;
  window.size = 2 * kPageSize;

  uintptr_t third = 0;
  error = desktop::base::vmarMap(&window, &third);
  debugf("A window onto its last two pages at %p: %ld, which begins \"%s\".\n",
         reinterpret_cast<void *>(third), static_cast<long>(error),
         reinterpret_cast<char *>(third));

  // An offset that is not page aligned and a cache attribute that would contradict the one the
  // kernel already has these pages under are kInvalid, which is 22. A window running off the end
  // of the pageset is kOutOfBounds, which is 34. A pageset handle that names a reservation instead
  // is kBadFile, which is 9.
  auto rejected = request;
  uintptr_t nowhere = 0;
  rejected.pagesetOffset = 1;
  debugf("Unaligned pageset offset: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&rejected, &nowhere)));

  rejected = request;
  rejected.pagesetOffset = 2 * kPageSize;
  debugf("A window running off the end of the pageset: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&rejected, &nowhere)));

  rejected = request;
  rejected.protection = static_cast<long>(desktop::MemoryPermissions::kNoAccess);
  uintptr_t inaccessible = 0;
  error = desktop::base::vmarMap(&rejected, &inaccessible);
  size_t inaccessibleRead = 0;
  auto refusedRead =
      desktop::base::debugWrite(reinterpret_cast<void *>(inaccessible), 1, &inaccessibleRead);
  auto refusedRaise = desktop::base::vmarProtect(
      vmar, inaccessible, kExtent, static_cast<long>(desktop::MemoryPermissions::kRead));
  debugf("Mapping protection nothing may touch: %ld, then reading and raising it: %ld, %ld.\n",
         static_cast<long>(error), static_cast<long>(refusedRead), static_cast<long>(refusedRaise));
  if ((error != desktop::SystemCallError::kSuccess) ||
      (refusedRead != desktop::SystemCallError::kAccess) ||
      (refusedRaise != desktop::SystemCallError::kAccess)) {
    return 1;
  }

  // Ordinary memory is in the kernel's direct map as write-back, and a second view of it with
  // another cache type is two views that need not agree. What the attribute is for is memory that
  // is not RAM, which this pageset is not.
  rejected = request;
  rejected.cacheAttributes = static_cast<long>(desktop::MemoryCache::kUncacheable);
  auto refusedCache = desktop::base::vmarMap(&rejected, &nowhere);
  debugf("An uncacheable mapping of ordinary memory: %ld.\n", static_cast<long>(refusedCache));
  if (refusedCache != desktop::SystemCallError::kInvalid) {
    return 1;
  }

  // Taking a device's interrupt line is authority a program either was granted or can never have.
  // Test receives no System handle, so it has nothing even to present.
  desktop::InterruptHandle line;
  auto refusedInterrupt = desktop::base::interruptCreate(desktop::SystemHandle(), 0, 0, &line);
  debugf("Taking an interrupt line: %ld.\n", static_cast<long>(refusedInterrupt));
  if (refusedInterrupt != desktop::SystemCallError::kBadFile) {
    return 1;
  }

  // And the I/O ports, which are the same rule about a different space: reaching one takes a System
  // handle carrying the right, and an ordinary program holds no System handle at all. Whether a
  // handle that does carry it works is the test service's to say; see testServiceCaller.
  auto refusedPorts = desktop::base::ioPortsGrant(desktop::SystemHandle(), 0x3f8, 8);
  debugf("Taking a range of I/O ports: %ld.\n", static_cast<long>(refusedPorts));
  if (refusedPorts != desktop::SystemCallError::kBadFile) {
    return 1;
  }

  // Reading the kernel's generator is every program's; crediting it is a driver's. Two reads that
  // agree would mean the key never moved. See kernel/random.md.
  uint8_t randomBytes[2][32] = {};
  desktop::base::logInfo("Reading random bytes with a five-second seed timeout.");
  auto firstRandom = desktop::base::randomRead(randomBytes[0], sizeof(randomBytes[0]), 5000000);
  if (firstRandom != desktop::SystemCallError::kSuccess) {
    if (firstRandom == desktop::SystemCallError::kTimedOut) {
      desktop::base::logError("The random generator was not seeded within five seconds.");
    } else {
      desktop::base::logError("The first random read failed with %ld.",
                              static_cast<long>(firstRandom));
    }
    return 1;
  }
  auto secondRandom = desktop::base::randomRead(randomBytes[1], sizeof(randomBytes[1]), 0);
  auto unwritableRandom = desktop::base::randomRead(nullptr, sizeof(randomBytes[0]), 0);
  auto refusedSeed =
      desktop::base::randomAdd(desktop::SystemHandle(), randomBytes[0], sizeof(randomBytes[0]));
  debugf("Reading random bytes: %ld and %ld, into nothing %ld; crediting them: %ld.\n",
         static_cast<long>(firstRandom), static_cast<long>(secondRandom),
         static_cast<long>(unwritableRandom), static_cast<long>(refusedSeed));
  if ((firstRandom != desktop::SystemCallError::kSuccess) ||
      (secondRandom != desktop::SystemCallError::kSuccess) ||
      !memcmp(randomBytes[0], randomBytes[1], sizeof(randomBytes[0])) ||
      (unwritableRandom != desktop::SystemCallError::kAccess) ||
      (refusedSeed != desktop::SystemCallError::kBadFile)) {
    return 1;
  }

  // Stopping the machine is authority for the same reason crediting the generator is, and this
  // program was given none: an ordinary program holds no System handle at all, so the call cannot
  // even reach the rights check. Running it here is safe precisely because it is refused -- see
  // services/power.md for what is allowed to ask.
  auto refusedPower =
      desktop::base::systemPower(desktop::SystemHandle(), desktop::SystemPowerAction::kOff);
  debugf("Asking the machine to stop: %ld.\n", static_cast<long>(refusedPower));
  if (refusedPower != desktop::SystemCallError::kBadFile) {
    return 1;
  }

  // Contiguous memory is the one call that says where memory is, which is half of what pointing a
  // device at a buffer takes. An ordinary program receives no System handle and cannot ask.
  desktop::PagesetHandle contiguous;
  uintptr_t physical = 0;
  auto system = desktop::base::systemHandle();
  auto refusedContiguous =
      desktop::base::pagesetCreateContiguous(system, 4 * kPageSize, 0, &contiguous, &physical);
  debugf("Asking for contiguous memory: %ld.\n", static_cast<long>(refusedContiguous));
  if (system.isValid() || (refusedContiguous != desktop::SystemCallError::kBadFile)) {
    return 1;
  }

  uintptr_t scatteredAddresses[4] = {};
  desktop::PagesetHandle scattered;
  auto refusedScatter = desktop::base::pagesetCreateScatter(
      system, sizeof(scatteredAddresses) / sizeof(scatteredAddresses[0]) * kPageSize, 0, &scattered,
      scatteredAddresses);
  debugf("Asking for scattered device memory: %ld.\n", static_cast<long>(refusedScatter));
  if (refusedScatter != desktop::SystemCallError::kBadFile) {
    return 1;
  }

  rejected = request;
  rejected.pageset = desktop::PagesetHandle(static_cast<uint64_t>(vmar));
  debugf("A pageset handle that names the reservation: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&rejected, &nowhere)));

  // Closing the handle the pageset was created with, while three mappings still show it. The
  // mappings hold it up, so everything below still works -- including producing a page that has
  // never been touched, which nothing but the pageset could do.
  debugf("Closing the pageset handle while it is mapped: %ld.\n",
         static_cast<long>(desktop::base::handleClose(pageset)));

  debugf("The first mapping still says \"%s\", and its untouched last page reads as %u.\n", memory,
         static_cast<unsigned char>(memory[3 * kPageSize]));

  // Releasing one mapping takes the addresses and the entries, and leaves the pages: they are the
  // pageset's, and something else still shows them. Anonymous memory would be gone here.
  debugf("Releasing the first mapping: %ld, and the second still says \"%s\".\n",
         static_cast<long>(desktop::base::vmarFree(vmar, first, kExtent)),
         reinterpret_cast<char *>(second));

  // And now nothing names the pageset: the reservation goes, both remaining mappings with it, and
  // the pages behind them are freed by the pageset itself rather than by either mapping.
  debugf("Closing the reservation: %ld.\n", static_cast<long>(desktop::base::handleClose(vmar)));

  // Which is the one thing above that no result can show, so it is worth a little of the boot. Each
  // turn below maps two megabytes and touches every page of it, so that every page is really
  // produced, and then drops the reservation and the pageset together. The turns are kept few
  // enough that the boot does not wait on them, which is short of proving the point: a page that
  // outlived the pageset it came from leaks two megabytes a turn here, and what stops is whichever
  // later part of the boot asks for memory that is no longer there.
  constexpr size_t kTurnPages = 512;
  constexpr int kTurns = 64;
  for (int turn = 0; turn < kTurns; ++turn) {
    desktop::PagesetHandle each;
    desktop::VmarHandle region;
    uintptr_t start = 0;

    error = desktop::base::pagesetCreate(kTurnPages * kPageSize, &each);
    if (error == desktop::SystemCallError::kSuccess) {
      error = desktop::base::pagesetAlloc(each, 0, kTurnPages * kPageSize);
    }

    if (error == desktop::SystemCallError::kSuccess) {
      error = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, kTurnPages * kPageSize,
                                         &start, &region);
    }

    if (error != desktop::SystemCallError::kSuccess) {
      debugf("Preparing turn %d failed with %ld.\n", turn, static_cast<long>(error));
      return 1;
    }

    desktop::VmarMapRequest turnRequest = request;
    turnRequest.vmar = region;
    turnRequest.pageset = each;
    turnRequest.size = kTurnPages * kPageSize;

    uintptr_t mapped = 0;
    error = desktop::base::vmarMap(&turnRequest, &mapped);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("Mapping turn %d failed with %ld.\n", turn, static_cast<long>(error));
      return 1;
    }

    // A write rather than a read, so that nothing can satisfy it with a page shared by everything
    // that has not been written to. There is no such page yet, and this is what would notice one.
    for (size_t page = 0; page < kTurnPages; ++page) {
      reinterpret_cast<char *>(mapped)[page * kPageSize] = static_cast<char>(turn);
    }

    desktop::base::handleClose(each);
    desktop::base::handleClose(region);
  }

  debugf("%d megabytes of pageset pages produced and given back, two megabytes at a time.\n",
         kTurns * 2);

  return 0;
}

// Exercises taking a read-only pageset mapping into local memory, which is what vmarAlloc does over
// one.
//
// The results no call can report are that the copy is a copy and that it is taken no sooner than it
// has to be. Writing through it has to work where writing through the mapping did not, the
// pageset's own page has to be what it was afterwards, and a write made to the pageset in between
// has to show through a page nothing has written to yet and stop showing from the write that copies
// it. All of which is only visible through a second mapping of the same pages.
static int copyPageset() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 4;
  constexpr size_t kExtent = kPages * kPageSize;

  // Three pages of four claimed. The fourth is one the mapping shows the place of and the pageset
  // does not have, which is nothing to copy rather than a page of something.
  desktop::PagesetHandle pageset;
  desktop::VmarHandle vmar;
  uintptr_t reserved = 0;

  auto error = desktop::base::pagesetCreate(kExtent, &pageset);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::pagesetAlloc(pageset, 0, 3 * kPageSize);
  }

  if (error == desktop::SystemCallError::kSuccess) {
    error =
        desktop::base::vmarReserve(desktop::kCurrentAddressSpace, 64 * kPageSize, &reserved, &vmar);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Preparing a pageset to copy failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.size = kExtent;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kReadWrite);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = pageset;

  // The writable mapping, which is where the content is written and where it is looked at again
  // once something else claims to have copied it.
  uintptr_t shared = 0;
  error = desktop::base::vmarMap(&request, &shared);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Mapping the pageset to fill it failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  auto source = reinterpret_cast<char *>(shared);
  strcpy(source, "The pageset's first page.");
  strcpy(source + kPageSize, "The pageset's second page.");
  strcpy(source + 2 * kPageSize, "The pageset's third page.");

  auto readOnly = request;
  readOnly.protection = static_cast<long>(desktop::MemoryPermissions::kRead);

  uintptr_t view = 0;
  error = desktop::base::vmarMap(&readOnly, &view);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Mapping it read-only failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Read before it is taken over, which leaves the first page's entry in place and the other three
  // without one: what happens next has to run over both.
  auto copy = reinterpret_cast<char *>(view);
  debugf("A read-only mapping at %p begins \"%s\".\n", reinterpret_cast<void *>(view), copy);

  uintptr_t taken = 0;
  error = desktop::base::vmarAlloc(
      vmar, view, kExtent, static_cast<long>(desktop::MemoryPermissions::kReadWrite), &taken);
  debugf("Allocating over the whole of it: %ld, at %p.\n", static_cast<long>(error),
         reinterpret_cast<void *>(taken));
  if (error != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  // What the pageset had, page by page, and then the page it never claimed -- which is the new page
  // of zeroes an address nothing backed at all would have given.
  debugf("It says \"%s\", then \"%s\", then \"%s\", and its fourth page reads as %u.\n", copy,
         copy + kPageSize, copy + 2 * kPageSize, static_cast<unsigned char>(copy[3 * kPageSize]));

  // Nothing has been copied yet, which is what makes this copy-on-write rather than a copy taken
  // when it was asked for: the second page is still the pageset's, so a write through the pageset
  // shows through it.
  strcpy(source + kPageSize, "Written to the pageset after the copy was asked for.");
  debugf("Before it is written to, the second page says \"%s\".\n", copy + kPageSize);

  // And the write that takes the copy, after which the two go their own ways.
  strcpy(copy + kPageSize, "Written through the copy's second page.");
  strcpy(source + kPageSize, "Written to the pageset once more.");
  debugf("After it is written to, it says \"%s\" while the pageset says \"%s\".\n",
         copy + kPageSize, source + kPageSize);

  // A write the kernel makes rather than one this does, into the third page, which nothing has
  // written to yet. It arrives through the direct map, where the entry that refuses a write has no
  // effect, so the copy has to be taken before the out parameter is stored -- otherwise the address
  // written to would be the pageset's page and every other mapping would see it.
  auto into = reinterpret_cast<uintptr_t *>(copy + 2 * kPageSize);
  error = desktop::base::vmarAlloc(vmar, 0, kPageSize,
                                   static_cast<long>(desktop::MemoryPermissions::kReadWrite), into);
  debugf("An out parameter written into an uncopied page: %ld, and the pageset's third page still "
         "says \"%s\".\n",
         static_cast<long>(error), source + 2 * kPageSize);

  // The write the read-only mapping refused, and then the whole point: the pageset's own page is
  // not what was written to.
  strcpy(copy, "Written through the copy.");
  strcpy(copy + 3 * kPageSize, "Written to the page the pageset never had.");
  debugf("Written through it: \"%s\", while the pageset still says \"%s\".\n", copy, source);

  // Every kind of COW entry is present now: shared, copied by user mode, copied for a kernel write,
  // and private anonymous. Removing access must retain all four and restoring it must preserve
  // which pages belong to this mapping rather than to the pageset.
  error = desktop::base::vmarProtect(vmar, view, kExtent,
                                     static_cast<long>(desktop::MemoryPermissions::kNoAccess));
  size_t protectedWrite = 0;
  auto refused = desktop::base::debugWrite(copy, 1, &protectedWrite);
  auto restored = desktop::base::vmarProtect(
      vmar, view, kExtent, static_cast<long>(desktop::MemoryPermissions::kReadWrite));
  if (error != desktop::SystemCallError::kSuccess || refused != desktop::SystemCallError::kAccess ||
      restored != desktop::SystemCallError::kSuccess ||
      strcmp(copy, "Written through the copy.") != 0 ||
      strcmp(copy + kPageSize, "Written through the copy's second page.") != 0 ||
      strcmp(source, "The pageset's first page.") != 0 ||
      strcmp(source + kPageSize, "Written to the pageset once more.") != 0) {
    debugf("Protecting and restoring copied memory failed: %ld, %ld, %ld.\n",
           static_cast<long>(error), static_cast<long>(refused), static_cast<long>(restored));
    return 1;
  }

  strcpy(copy, "Written after restoring the copy.");
  if (strcmp(source, "The pageset's first page.") != 0) {
    debugf("A restored copied page changed the pageset behind it.\n");
    return 1;
  }

  // The same addresses again, which are ordinary local memory now: nothing left to copy, and the
  // pages that are there are left where they are.
  uintptr_t again = 0;
  debugf(
      "Allocating over it a second time: %ld, and it still says \"%s\".\n",
      static_cast<long>(desktop::base::vmarAlloc(
          vmar, view, kExtent, static_cast<long>(desktop::MemoryPermissions::kReadWrite), &again)),
      copy);

  // A writable mapping is refused, because a copy of it would stop showing the writes that
  // everything else mapping those pages can still make. kInvalid, which is 22.
  uintptr_t refusedAddress = 0;
  debugf("Allocating over the writable mapping: %ld.\n",
         static_cast<long>(desktop::base::vmarAlloc(
             vmar, shared, kExtent, static_cast<long>(desktop::MemoryPermissions::kReadWrite),
             &refusedAddress)));

  // A range that begins where nothing is and ends inside a read-only mapping, to show that the two
  // are one operation: zeroes where there was nothing, the pageset's page where the mapping was.
  auto edge = readOnly;
  edge.requestedStart = reserved + 32 * kPageSize;
  edge.size = 2 * kPageSize;

  uintptr_t mapped = 0;
  error = desktop::base::vmarMap(&edge, &mapped);
  if (error == desktop::SystemCallError::kSuccess) {
    uintptr_t straddling = 0;
    error = desktop::base::vmarAlloc(vmar, mapped - 2 * kPageSize, 4 * kPageSize,
                                     static_cast<long>(desktop::MemoryPermissions::kReadWrite),
                                     &straddling);

    auto across = reinterpret_cast<char *>(mapped - 2 * kPageSize);
    debugf("Allocating across the edge of a read-only mapping: %ld. It reads as %u, then \"%s\".\n",
           static_cast<long>(error), static_cast<unsigned char>(across[0]), across + 2 * kPageSize);
  }

  debugf("Closing the copy's reservation and pageset: %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(vmar)),
         static_cast<long>(desktop::base::handleClose(pageset)));

  return 0;
}

// Exercises pagesets.
//
// A pageset is pages without an address: it is not anywhere until vmarMap places it in a
// reservation, which is a call that does not exist yet. Nothing here can read or write a page of
// one, so what is checked is the shape of the calls -- that a pageset is created, that a size is
// rounded rather than refused, that the sizes and ranges it will not accept are refused, and that
// closing the handle is what destroys it.
//
// What allocating proves is what it does not do: the loop at the end claims every page of half a
// terabyte of pagesets on a machine with half a gigabyte of memory. That can only work because a
// claimed page is a promise rather than a page.
static int usePagesets() {
  constexpr size_t kPageSize = 0x1000;

  // The largest pageset the kernel will create. It is a bound on the table describing the pages
  // rather than on memory, since none of these pages exist yet.
  constexpr size_t kMaxSize = 0x40000000;

  desktop::PagesetHandle pageset;
  auto error = desktop::base::pagesetCreate(4 * kPageSize, &pageset);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created a pageset of %llu pages: handle %llu.\n", 4ull,
         static_cast<unsigned long long>(static_cast<uint64_t>(pageset)));

  // A size the kernel rounds up rather than refuses, which is what makes one byte a whole page.
  desktop::PagesetHandle rounded;
  debugf("Creating one of a single byte: %ld.\n",
         static_cast<long>(desktop::base::pagesetCreate(1, &rounded)));

  // A size of zero, one that overflows the rounding to a page count of nothing, and one past what
  // a pageset may be are all kInvalid, which is EINVAL, which is 22. The middle one is the
  // interesting case: a rounding that wrapped would produce a tiny pageset for an enormous request
  // rather than an error.
  desktop::PagesetHandle rejected;
  debugf("Zero: %ld. Overflowing the rounding: %ld. Past the limit: %ld.\n",
         static_cast<long>(desktop::base::pagesetCreate(0, &rejected)),
         static_cast<long>(desktop::base::pagesetCreate(SIZE_MAX, &rejected)),
         static_cast<long>(desktop::base::pagesetCreate(kMaxSize + kPageSize, &rejected)));

  // Nowhere to report the handle, which is refused before anything is created rather than after.
  // kAccess is EFAULT, which is 14.
  debugf("With nowhere to put the handle: %ld.\n",
         static_cast<long>(desktop::base::pagesetCreate(kPageSize, nullptr)));

  // Claiming pages within it. The whole pageset, then one page in the middle of what was just
  // claimed: a page that is already allocated is left as it is, so the second call is not an error
  // and costs nothing. Neither produces any memory -- that waits for a mapping to be touched -- so
  // what these results say is that the range was acceptable.
  debugf("Allocating all four pages: %ld. One in the middle again: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 0, 4 * kPageSize)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, kPageSize, 1)));

  // An offset that is not page aligned and a size of zero are kInvalid, which is 22. An offset past
  // the end, and a range that starts inside the pageset and runs off it, are kOutOfBounds, which is
  // ERANGE, which is 34. The last is the one worth having: a range is refused as a whole rather
  // than clipped to what fits.
  debugf("Unaligned offset: %ld. Zero size: %ld. Past the end: %ld. Running off the end: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 1, kPageSize)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 0, 0)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 4 * kPageSize, kPageSize)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 3 * kPageSize, 2 * kPageSize)));

  // A size the kernel rounds up, in the pageset that is a single page: one byte claims the page.
  debugf("Allocating one byte of the single page one: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(rounded, 0, 1)));

  if (auto result = mapPageset()) {
    return result;
  }

  if (auto result = copyPageset()) {
    return result;
  }

  debugf("Closing them: %ld, %ld.\n", static_cast<long>(desktop::base::handleClose(pageset)),
         static_cast<long>(desktop::base::handleClose(rounded)));

  // The handle named the only reference, so it names nothing now -- and neither does anything that
  // was allocated in what it named.
  debugf("Closing one again: %ld. Allocating in it: %ld.\n",
         static_cast<long>(desktop::base::handleClose(pageset)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 0, kPageSize)));

  // Create the largest pageset there is, claim every page of it and close it, a few times over. One
  // turn claims a gigabyte on a machine with half of one: a claim that produced pages runs out on
  // the first, which is the cheaper half of this and needs no repetition.
  //
  // The other half is the table describing those pages, which is two megabytes a turn and is the
  // whole cost of the loop -- so a count large enough that a leaked table outweighs the machine is
  // also a count that spends seconds of every boot building tables. The few turns here catch a
  // table freed on a path that only the second and later turns take.
  constexpr int kTurns = 32;
  for (int i = 0; i < kTurns; ++i) {
    desktop::PagesetHandle each;
    error = desktop::base::pagesetCreate(kMaxSize, &each);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("pagesetCreate failed on iteration %d with %ld.\n", i, static_cast<long>(error));
      return 1;
    }

    error = desktop::base::pagesetAlloc(each, 0, kMaxSize);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("pagesetAlloc failed on iteration %d with %ld.\n", i, static_cast<long>(error));
      return 1;
    }

    desktop::base::handleClose(each);
  }

  debugf("Created, filled and closed %d pagesets of a gigabyte each.\n", kTurns);
  return 0;
}

namespace {
constexpr size_t kPagerPageSize = 0x1000;

struct PagerAccess {
  volatile unsigned char *address;
  std::atomic<int> *ready;
  std::atomic<bool> *go;
  unsigned char value = 0;
};

void *readPagedByte(void *context) {
  auto &access = *static_cast<PagerAccess *>(context);
  access.ready->fetch_add(1, std::memory_order_release);
  while (!access.go->load(std::memory_order_acquire)) {
  }
  access.value = *access.address;
  return nullptr;
}

struct PagerAnswer {
  desktop::PortHandle port;
  desktop::PagerHandle pager;
  desktop::PagesetHandle target;
  desktop::PagesetHandle source;
  size_t expectedOffset;
  size_t expectedLength;
  size_t sourceOffset;
  size_t size;

  // A page of `target` the pager has not supplied. If given, this thread checks that it is refused
  // as a system call buffer while it holds the request -- which is the one case that would be
  // waiting for itself.
  const void *refused = nullptr;

  int failures = 0;
};

void *answerPageRequest(void *context) {
  auto &answer = *static_cast<PagerAnswer *>(context);
  desktop::PortPacket packet{};
  size_t count = 1;
  auto error = desktop::base::portWait(answer.port, &packet, &count, -1);
  if ((error != desktop::SystemCallError::kSuccess) || (count != 1) ||
      (packet.type != desktop::PortPacket::Type::kPager) ||
      (packet.pager.command != desktop::PagerCommand::kRead) ||
      (packet.pager.offset != answer.expectedOffset) ||
      (packet.pager.length != answer.expectedLength)) {
    ++answer.failures;
    desktop::base::pagerFailPages(answer.pager, answer.target, answer.expectedOffset,
                                  answer.expectedLength,
                                  static_cast<long>(desktop::SystemCallError::kUnexpected));
    return nullptr;
  }

  // This thread is the one expected to answer, so it is the one that may not wait for the answer.
  if (answer.refused) {
    auto refused = desktop::base::portSend(
        answer.port, static_cast<const desktop::PortPacket *>(answer.refused));
    if (refused != desktop::SystemCallError::kAccess) {
      ++answer.failures;
    }
  }

  error = desktop::base::pagerSupplyPages(answer.pager, answer.target, answer.expectedOffset,
                                          answer.source, answer.sourceOffset, answer.size);
  if (error != desktop::SystemCallError::kSuccess) {
    ++answer.failures;
    desktop::base::pagerFailPages(answer.pager, answer.target, answer.expectedOffset,
                                  answer.expectedLength,
                                  static_cast<long>(desktop::SystemCallError::kUnexpected));
  }
  return nullptr;
}

// What a first write asks, and the answer that lets it through.
struct PagerWrite {
  desktop::PortHandle port;
  desktop::PagerHandle pager;
  desktop::PagesetHandle target;
  size_t expectedOffset;
  size_t expectedLength;
  int failures = 0;
};

void *answerWriteRequest(void *context) {
  auto &answer = *static_cast<PagerWrite *>(context);
  desktop::PortPacket packet{};
  size_t count = 1;

  // A timeout rather than a wait without end, because the thing this is checking is that a packet
  // arrives at all: a page left writable when it should not be produces no fault, no request, and a
  // responder that would otherwise sit here for ever instead of reporting it.
  auto error = desktop::base::portWait(answer.port, &packet, &count, 10000000);
  if ((error != desktop::SystemCallError::kSuccess) || (count != 1) ||
      (packet.type != desktop::PortPacket::Type::kPager) ||
      (packet.pager.command != desktop::PagerCommand::kWrite)) {
    ++answer.failures;
    return nullptr;
  }

  // A run of the wrong length is counted and then granted anyway. Answering only what was expected
  // would leave the writer waiting for ever on a question nobody replied to, which is a hang rather
  // than a report.
  if ((packet.pager.offset != answer.expectedOffset) ||
      (packet.pager.length != answer.expectedLength)) {
    ++answer.failures;
  }

  if (desktop::base::pagerAllowWrites(answer.pager, answer.target, packet.pager.offset,
                                      packet.pager.length) != desktop::SystemCallError::kSuccess) {
    ++answer.failures;
  }

  return nullptr;
}

void *writePagedByte(void *context) {
  auto address = static_cast<volatile unsigned char *>(context);
  *address = 0x5a;
  return nullptr;
}
} // namespace

// Exercises the userspace pager as a backing object rather than as a virtual-address handler. The
// same pageset is mapped at several addresses, one request supplies the backing page for all of
// them, and a private mapping takes its copy only after the pager has supplied the source.
static int usePager() {
  constexpr uintptr_t kKey = 0x7465737450616765;
  int failures = 0;

  auto port = desktop::base::Port::create();
  auto pager = desktop::base::Pager::create(port);

  // Four pages, which is fewer than one fault asks for, so the first touch of any of them claims
  // the lot and one request answers for all four.
  auto target = pager.createPageset(kKey, 4 * kPagerPageSize);
  auto source = desktop::base::Pageset::create(4 * kPagerPageSize);
  source.alloc(0, 4 * kPagerPageSize);

  auto sourceVmar =
      desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, 4 * kPagerPageSize);
  auto sourceBytes = reinterpret_cast<unsigned char *>(
      sourceVmar.map(source, 4 * kPagerPageSize, desktop::MemoryPermissions::kReadWrite));

  memset(sourceBytes, 0, 4 * kPagerPageSize);
  sourceBytes[0] = 0x31;
  sourceBytes[kPagerPageSize] = 0x42;
  sourceBytes[2 * kPagerPageSize] = 0x53;
  sourceBytes[3 * kPagerPageSize] = 0x64;

  auto mappings =
      desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, 8 * kPagerPageSize);
  auto first = mappings.map(target, 4 * kPagerPageSize, desktop::MemoryPermissions::kRead);
  auto alias = mappings.map(target, kPagerPageSize, desktop::MemoryPermissions::kRead,
                            desktop::MemoryCache::kWriteBack, 0);

  // Two threads on one page, so that the one request is what both of them wait on.
  std::atomic<int> ready = 0;
  std::atomic<bool> go = false;
  PagerAccess accesses[2] = {
      {reinterpret_cast<volatile unsigned char *>(first), &ready, &go},
      {reinterpret_cast<volatile unsigned char *>(first), &ready, &go},
  };
  pthread_t readers[2];
  for (size_t i = 0; i < 2; ++i) {
    if (pthread_create(&readers[i], nullptr, readPagedByte, &accesses[i])) {
      return failures + 1;
    }
  }

  PagerAnswer firstAnswer{port,
                          pager,
                          target,
                          source,
                          0,
                          4 * kPagerPageSize,
                          0,
                          4 * kPagerPageSize,
                          reinterpret_cast<const void *>(first)};
  pthread_t responder;
  if (pthread_create(&responder, nullptr, answerPageRequest, &firstAnswer)) {
    return failures + 1;
  }
  while (ready.load(std::memory_order_acquire) != 2) {
  }
  go.store(true, std::memory_order_release);

  for (auto &reader : readers) {
    pthread_join(reader, nullptr);
  }
  pthread_join(responder, nullptr);
  failures += firstAnswer.failures;
  failures += (accesses[0].value != 0x31) || (accesses[1].value != 0x31);
  failures += *reinterpret_cast<const unsigned char *>(alias) != 0x31;

  // The run the fault claimed, all of it supplied by that one request and all of it mapped by the
  // fault that resolved it. Reading these costs no further packet, which the check below says.
  failures += *reinterpret_cast<const unsigned char *>(first + kPagerPageSize) != 0x42;
  failures += *reinterpret_cast<const unsigned char *>(first + 2 * kPagerPageSize) != 0x53;
  failures += *reinterpret_cast<const unsigned char *>(first + 3 * kPagerPageSize) != 0x64;

  // And the source has lost them. Supplying moves the frames rather than copying them, so what is
  // behind those offsets now is a page of zeroes the source produces when something next asks --
  // which is what a program filling a buffer and handing it over has to know about it.
  uint32_t kept = 0;
  for (size_t index = 0; index < 4 * kPagerPageSize; ++index) {
    if (sourceBytes[index]) {
      ++kept;
    }
  }

  debugf("A supplied source keeps none of what it gave away: %s.\n", kept ? "no" : "yes");
  failures += kept != 0;

  desktop::PortPacket none{};
  size_t noneCount = 1;
  failures +=
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kNotReady;

  // A supplied page is a page a system call may be handed a pointer into. What it sends is whatever
  // the pager put there, so it is taken off the port again to leave nothing behind.
  failures += desktop::base::portSend(port, reinterpret_cast<const desktop::PortPacket *>(first)) !=
              desktop::SystemCallError::kSuccess;
  noneCount = 1;
  failures +=
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kSuccess;

  // And an unsupplied one is waited for rather than refused, which is what lets a program map a
  // file and pass part of it to a system call. Its own pageset, because everything in the one above
  // has arrived by now.
  auto blocked = pager.createPageset(kKey + 1, kPagerPageSize);
  auto blockedVmar = desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, kPagerPageSize);
  auto blockedAt = blockedVmar.map(blocked, kPagerPageSize, desktop::MemoryPermissions::kRead);

  // Filled again, the supply above having taken what was there.
  sourceBytes[0] = 0x31;

  PagerAnswer blockedAnswer{port,           pager, blocked,        source, 0,
                            kPagerPageSize, 0,     kPagerPageSize, nullptr};
  if (pthread_create(&responder, nullptr, answerPageRequest, &blockedAnswer)) {
    return failures + 1;
  }

  auto waited =
      desktop::base::portSend(port, reinterpret_cast<const desktop::PortPacket *>(blockedAt));
  pthread_join(responder, nullptr);
  failures += blockedAnswer.failures;
  failures += waited != desktop::SystemCallError::kSuccess;

  noneCount = 1;
  failures +=
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kSuccess;

  // Turn a mapping into private memory before touching it. Its first write must request the source
  // page, then copy it, then retry the write without changing the shared page beside it. Its own
  // pageset again, so that the write is what asks for the page.
  auto copied = pager.createPageset(kKey + 2, 2 * kPagerPageSize);
  auto copiedVmar =
      desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, 4 * kPagerPageSize);
  auto sharedAt = copiedVmar.map(copied, 2 * kPagerPageSize, desktop::MemoryPermissions::kRead);
  auto privateAt = copiedVmar.map(copied, kPagerPageSize, desktop::MemoryPermissions::kRead,
                                  desktop::MemoryCache::kWriteBack, kPagerPageSize);
  copiedVmar.alloc(kPagerPageSize, desktop::MemoryPermissions::kReadWrite, privateAt);

  sourceBytes[kPagerPageSize] = 0x42;

  // The private mapping shows the pageset's second page, so that is the offset its first write asks
  // for -- and the run stops there, because the page before it is not one this fault reached.
  PagerAnswer copiedAnswer{port,           pager,          copied,         source, kPagerPageSize,
                           kPagerPageSize, kPagerPageSize, kPagerPageSize, nullptr};
  if (pthread_create(&responder, nullptr, answerPageRequest, &copiedAnswer)) {
    return failures + 1;
  }

  pthread_t writer;
  if (pthread_create(&writer, nullptr, writePagedByte, reinterpret_cast<void *>(privateAt))) {
    return failures + 1;
  }
  pthread_join(writer, nullptr);
  pthread_join(responder, nullptr);
  failures += copiedAnswer.failures;

  // The private page took its copy and the pageset's own page is untouched, which the second
  // mapping of the same offset is what shows.
  failures += *reinterpret_cast<const unsigned char *>(privateAt) != 0x5a;
  failures += *reinterpret_cast<const unsigned char *>(sharedAt + kPagerPageSize) != 0x42;

  noneCount = 1;
  failures +=
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kNotReady;

  // Writing through a mapping of the cache. A supplied page is shown read only however the window
  // was set up, so the first write to one faults and asks the pager where the bytes will go before
  // it is allowed to happen -- which is where a file system extends a chain or says the volume is
  // full. See services/files.md.
  auto written = pager.createPageset(kKey + 4, 2 * kPagerPageSize);
  auto writtenVmar =
      desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, 2 * kPagerPageSize);
  auto writtenAt =
      writtenVmar.map(written, 2 * kPagerPageSize, desktop::MemoryPermissions::kReadWrite);

  sourceBytes[0] = 0x71;
  sourceBytes[kPagerPageSize] = 0x72;

  PagerAnswer writtenAnswer{
      port, pager, written, source, 0, 2 * kPagerPageSize, 0, 2 * kPagerPageSize, nullptr};
  if (pthread_create(&responder, nullptr, answerPageRequest, &writtenAnswer)) {
    return failures + 1;
  }

  auto arrived = *reinterpret_cast<volatile const unsigned char *>(writtenAt);
  pthread_join(responder, nullptr);
  failures += writtenAnswer.failures;
  failures += arrived != 0x71;

  // The page is there and readable, and still not one anything may write to. What that costs is one
  // request covering the run of pages the write found in the same state.
  PagerWrite grant{port, pager, written, 0, 2 * kPagerPageSize, 0};
  if (pthread_create(&responder, nullptr, answerWriteRequest, &grant)) {
    return failures + 1;
  }
  if (pthread_create(&writer, nullptr, writePagedByte, reinterpret_cast<void *>(writtenAt))) {
    return failures + 1;
  }

  pthread_join(writer, nullptr);
  pthread_join(responder, nullptr);
  failures += grant.failures;
  failures += *reinterpret_cast<const unsigned char *>(writtenAt) != 0x5a;

  // Writeback. What comes back is a copy of the pages that were written and a bit apiece saying
  // which, which is what a pager hands to a block driver.
  auto collected = desktop::base::Pageset::create(2 * kPagerPageSize);
  collected.alloc(0, 2 * kPagerPageSize);

  uint64_t dirty = 0;
  failures += desktop::base::pagerCollectPages(pager, written, 0, collected, 2 * kPagerPageSize,
                                               &dirty) != desktop::SystemCallError::kSuccess;
  debugf("Collecting a written page reported %llu.\n", static_cast<unsigned long long>(dirty));
  failures += dirty != 1;

  auto collectedVmar =
      desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, 2 * kPagerPageSize);
  auto collectedBytes = reinterpret_cast<const unsigned char *>(
      collectedVmar.map(collected, 2 * kPagerPageSize, desktop::MemoryPermissions::kRead));
  failures += collectedBytes[0] != 0x5a;
  failures += collectedBytes[kPagerPageSize] != 0;

  // And the page went back to being one that has to ask. That is what says the collect reached
  // through the reverse map and took the write out of this mapping, rather than only clearing a bit
  // the mapping was never told about -- a page left writable would take no fault, send no request,
  // and leave the responder below with nothing to answer.
  //
  // One page this time rather than two. Only what was written is collected, so the page beside it
  // still holds the grant it was given and never used, and a run stops where the state changes.
  PagerWrite again{port, pager, written, 0, kPagerPageSize, 0};
  if (pthread_create(&responder, nullptr, answerWriteRequest, &again)) {
    return failures + 1;
  }
  if (pthread_create(&writer, nullptr, writePagedByte, reinterpret_cast<void *>(writtenAt))) {
    return failures + 1;
  }

  pthread_join(writer, nullptr);
  pthread_join(responder, nullptr);
  failures += again.failures;

  // Growing, which is what a file that grew is. The pages that were there stay where they were and
  // the mapping that showed them still does; reaching the new ones is a second mapping.
  written.resize(4 * kPagerPageSize);
  failures += *reinterpret_cast<const unsigned char *>(writtenAt + kPagerPageSize) != 0x72;

  auto grownVmar =
      desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, 4 * kPagerPageSize);
  auto grownAt = grownVmar.map(written, 4 * kPagerPageSize, desktop::MemoryPermissions::kRead);
  failures += *reinterpret_cast<const unsigned char *>(grownAt) != 0x5a;

  // A pageset may not be made smaller. A mapping keeps the window it was given, so pages that went
  // would be addresses inside it that no longer resolve.
  failures +=
      desktop::base::pagesetResize(written, kPagerPageSize) != desktop::SystemCallError::kInvalid;

  failures +=
      desktop::base::pagerDetachPageset(pager, written) != desktop::SystemCallError::kSuccess;
  noneCount = 1;
  failures +=
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kSuccess;

  // A page nothing will ever produce, and the completion the pager is owed for the pageset it can
  // stop hearing about.
  auto broken = pager.createPageset(kKey + 3, kPagerPageSize);
  failures +=
      desktop::base::pagerFailPages(pager, broken, 0, kPagerPageSize,
                                    static_cast<long>(desktop::SystemCallError::kUnexpected)) !=
      desktop::SystemCallError::kSuccess;
  failures +=
      desktop::base::pagerDetachPageset(pager, target) != desktop::SystemCallError::kSuccess;

  desktop::PortPacket complete{};
  size_t completeCount = 1;
  auto completed = desktop::base::portWait(port, &complete, &completeCount, -1);
  failures += (completed != desktop::SystemCallError::kSuccess) || (completeCount != 1) ||
              (complete.type != desktop::PortPacket::Type::kPager) || (complete.key != kKey) ||
              (complete.pager.command != desktop::PagerCommand::kComplete);

  debugf("Userspace pager checks: %s.\n", failures ? "failed" : "passed");
  return failures;
}

// Reads what the system booted from, and maps memory the system never allocated.
//
// There is no file system yet, so the archive the boot loader delivered is the only place a program
// can get at anything it did not bring with it. The kernel keeps it as a pageset rather than as a
// copy, which is why this reads the same bytes the kernel read at boot instead of a duplicate of
// them -- and why the mapping below is read-only.
static int readBootArchive() {
  constexpr size_t kPageSize = 0x1000;

  desktop::PagesetHandle archive;
  size_t extent = 0;
  auto error = desktop::base::pagesetBootArchive(&archive, &extent);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetBootArchive failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("The boot archive is %llu bytes, handle %llu.\n", static_cast<unsigned long long>(extent),
         static_cast<unsigned long long>(static_cast<uint64_t>(archive)));

  uintptr_t reserved = 0;
  desktop::VmarHandle vmar;
  error = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, extent + 64 * kPageSize,
                                     &reserved, &vmar);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Reserving somewhere to read it failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.size = extent;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kRead);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = archive;

  uintptr_t start = 0;
  error = desktop::base::vmarMap(&request, &start);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Mapping the boot archive failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // The handle carries no kWrite, so there is no way to ask for a mapping that could change what
  // every other reader of the archive sees. This is the rights system doing the thing the archive's
  // being shared made necessary.
  desktop::VmarMapRequest writable = request;
  writable.protection = static_cast<long>(desktop::MemoryPermissions::kReadWrite);
  uintptr_t nowhere = 0;
  debugf("Mapping the boot archive writable: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&writable, &nowhere)));

  // The archive's pages are at a physical address the kernel was told about rather than ones it
  // allocated, and they are still RAM -- the direct map reaches them, so an uncached view of them
  // is refused exactly as it is for memory a program allocated itself. What the attribute is for is
  // a pageset over something that is not memory, which is a device's registers and nothing a
  // program can make for itself.
  desktop::VmarMapRequest uncached = request;
  uncached.cacheAttributes = static_cast<long>(desktop::MemoryCache::kStrongUncacheable);
  auto refusedUncached = desktop::base::vmarMap(&uncached, &nowhere);
  debugf("Mapping the boot archive uncached: %ld.\n", static_cast<long>(refusedUncached));
  if (refusedUncached != desktop::SystemCallError::kInvalid) {
    return 1;
  }

  desktop::BootArchive reader(reinterpret_cast<const void *>(start), extent);
  if (!reader) {
    debugf("The mapped boot archive is invalid: %s.\n",
           desktop::bootArchiveStatusMessage(reader.status()));
    return 1;
  }

  printf("Boot archive: %llu files.\n", static_cast<unsigned long long>(reader.count()));
  debugf("Mapped it at %p.\n", reinterpret_cast<void *>(start));
  for (auto file : reader) {
    debugf("  %.*s, %llu bytes at offset %llu.\n", static_cast<int>(file.path.size()),
           file.path.data(), static_cast<unsigned long long>(file.size),
           static_cast<unsigned long long>(file.offset));
  }

  // What the build packs. Every count below is derived from this, so adding a program to the
  // archive is adding a line here rather than a line here and a set of numbers that have to agree
  // with it -- which is what went wrong every time a phase added a driver.
  //
  // The programs are the ones the system volume cannot be mounted without, and the Logger. There is
  // no /Desktop/Apps entry at all: this program is running off the volume, which is the whole point
  // -- the archive stops at a mounted volume and everything after it is an install. Every driver
  // manifest is here even so, because the Device Manager matches against these and only the images
  // were deferred.
  constexpr std::string_view kExpectedPaths[] = {
      "/Desktop/Libraries/libbase.so",
      "/Desktop/Libraries/libc++.so",
      "/Desktop/Libraries/libbase-cpp.so",
      "/Desktop/Libraries/libfilesystem.so",
      "/Desktop/Libraries/libpci.so",
      "/Desktop/Libraries/libvirtio.so",
      "/Desktop/Services/Loader",
      "/Desktop/Services/Logger",
      "/Desktop/Services/DeviceManager",
      "/Desktop/Services/Volumes",
      "/Desktop/Services/FatFs",
      "/Desktop/Services/DesktopFs",
      "/Desktop/Services/Vfs",
      "/Desktop/Services/PciBus",
      "/Desktop/Services/Ahci",
      "/Desktop/Services/AtaDisk",
      "/Desktop/Services/Xhci",
      "/Desktop/Services/UsbStorage",
      "/Desktop/Services/VirtioBlock",
#ifdef __x86_64__
      // The ACPI service, which is this architecture's alone and is in the archive rather than only
      // on the volume because every device the namespace describes is behind it -- including the
      // PCI host bridge the disk this volume is on hangs off.
      "/Desktop/Services/Acpi",
#endif
      "/Desktop/Manifests/Packages/logger.json",
      "/Desktop/Manifests/Packages/console.json",
      "/Desktop/Manifests/Packages/compositor.json",
      "/Desktop/Manifests/Packages/devicemanager.json",
      "/Desktop/Manifests/Packages/volumes.json",
      "/Desktop/Manifests/Packages/fatfs.json",
      "/Desktop/Manifests/Packages/desktopfs.json",
      "/Desktop/Manifests/Packages/vfs.json",
      "/Desktop/Manifests/Packages/pcibus.json",
      "/Desktop/Manifests/Packages/ahci.json",
      "/Desktop/Manifests/Packages/atadisk.json",
#ifdef __x86_64__
      "/Desktop/Manifests/Packages/acpi.json",
      // The PS/2 trio, which is this architecture's alone: an 8042 is reached through the I/O
      // ports, and the virt board has no I/O space.
      "/Desktop/Manifests/Packages/i8042.json",
      "/Desktop/Manifests/Packages/ps2keyboard.json",
      "/Desktop/Manifests/Packages/ps2mouse.json",
#endif
      "/Desktop/Manifests/Packages/xhci.json",
      "/Desktop/Manifests/Packages/usbstorage.json",
      "/Desktop/Manifests/Packages/usbkeyboard.json",
      "/Desktop/Manifests/Packages/usbpointer.json",
      "/Desktop/Manifests/Packages/virtioentropy.json",
      "/Desktop/Manifests/Packages/virtioblock.json",
      "/Desktop/Manifests/Packages/firmwarefb.json",
      "/Desktop/Manifests/Packages/virtiogpu.json",
      "/Desktop/Manifests/Packages/virtiokeyboard.json",
      "/Desktop/Manifests/Packages/virtiopointer.json",
      "/Desktop/Settings/System/Boot.json",
      "/Desktop/Settings/System/Log.json",
  };

  constexpr size_t kExpectedCount = sizeof(kExpectedPaths) / sizeof(kExpectedPaths[0]);
  if (reader.count() != kExpectedCount) {
    debugf("The boot archive should contain %llu files.\n",
           static_cast<unsigned long long>(kExpectedCount));
    return 1;
  }

  // Every directory those paths name, holding as many files as they name -- which catches a file
  // the archive has that nothing expects as well as one that is missing.
  constexpr std::string_view kDirectories[] = {
      "/Desktop/Apps",
      "/Desktop/Libraries",
      "/Desktop/Services",
      "/Desktop/Manifests/Packages",
      "/Desktop/Settings/System",
  };

  for (auto directory : kDirectories) {
    size_t expected = 0;
    for (auto path : kExpectedPaths) {
      if (path.starts_with(directory) && (path.size() > directory.size() + 1) &&
          (path[directory.size()] == '/') &&
          (path.find('/', directory.size() + 1) == std::string_view::npos)) {
        ++expected;
      }
    }

    size_t files = 0;
    for ([[maybe_unused]] auto file : reader.filesIn(directory)) {
      ++files;
    }

    debugf("  %.*s has %llu direct file(s), expecting %llu.\n", static_cast<int>(directory.size()),
           directory.data(), static_cast<unsigned long long>(files),
           static_cast<unsigned long long>(expected));
    if (files != expected) {
      return 1;
    }
  }

  for (auto path : kExpectedPaths) {
    desktop::BootArchive::File expected;
    if (!reader.find(path, expected)) {
      debugf("The boot archive does not contain %.*s.\n", static_cast<int>(path.size()),
             path.data());
      return 1;
    }
  }

  // Packages are below Manifests rather than direct files in it. This is the distinction the
  // non-recursive directory walk has to preserve for a later filesystem to use it as a directory.
  if (reader.filesIn("/Desktop/Manifests").begin() != reader.filesIn("/Desktop/Manifests").end()) {
    debugf("/Desktop/Manifests unexpectedly has a direct file.\n");
    return 1;
  }

  desktop::BootArchive::File image;
  if (!reader.find("/Desktop/Services/Loader", image)) {
    debugf("The boot archive does not contain /Desktop/Services/Loader.\n");
    return 1;
  }

  // The names alone would be there whether or not the payloads did, so read one. The Loader is the
  // one image the kernel itself reads out of this archive, and it arrived as an ELF image at an
  // offset the header named. Finding the magic where it should be is what says a binary payload
  // came through whole rather than a name and some zeroes.
  auto beginsWithElf = !memcmp(image.data, "\177ELF", 4);
  debugf("The image the Loader was started from %s with the ELF magic.\n",
         beginsWithElf ? "begins" : "does not begin");
  return beginsWithElf ? 0 : 1;
}

// Reads what the kernel found on this machine.
//
// The table is built out of ACPI on the PC and out of the flattened devicetree on the virt board,
// and nothing below can tell which: a device is a name, a list of identifiers, some register
// windows and some interrupts either way. That is the whole point of the table existing, so this
// checks the shape rather than the contents, and prints the names and identifiers so that a person
// can see whether the machine was described the way they expected.
static int readDeviceTable() {
  constexpr size_t kPageSize = 0x1000;

  desktop::PagesetHandle table;
  size_t extent = 0;
  auto error = desktop::base::pagesetDeviceTable(&table, &extent);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetDeviceTable failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("The device table is %llu bytes, handle %llu.\n", static_cast<unsigned long long>(extent),
         static_cast<unsigned long long>(static_cast<uint64_t>(table)));

  uintptr_t reserved = 0;
  desktop::VmarHandle vmar;
  error = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, extent + kPageSize, &reserved,
                                     &vmar);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Reserving somewhere to read it failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.size = extent;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kRead);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = table;

  uintptr_t start = 0;
  error = desktop::base::vmarMap(&request, &start);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Mapping the device table failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // The same thing the boot archive's handle refuses, for the same reason: every caller is handed
  // the one pageset, so a writable mapping would change what every other reader sees.
  desktop::VmarMapRequest writable = request;
  writable.protection = static_cast<long>(desktop::MemoryPermissions::kReadWrite);
  uintptr_t nowhere = 0;
  debugf("Mapping the device table writable: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&writable, &nowhere)));

  auto base = reinterpret_cast<const void *>(start);
  desktop::DeviceTable devices(base, extent);
  if (!devices) {
    debugf("The mapped device table is invalid: %s.\n",
           desktop::deviceTableStatusMessage(devices.status()));
    return 1;
  }

  printf("Firmware described %llu device(s):\n", static_cast<unsigned long long>(devices.count()));
  debugf("Mapped the device table at %p.\n", base);
  if (!devices.count()) {
    debugf("The device table describes nothing, and every machine has something.\n");
    return 1;
  }

  for (auto device : devices) {
    printf("  %.*s\n", static_cast<int>(device.name.size()), device.name.data());

    for (auto identifier : device.identifiers) {
      printf("    is %.*s\n", static_cast<int>(identifier.size()), identifier.data());
    }

    for (uint32_t i = 0; i < device.registerCount; ++i) {
      debugf("    at %llx, %llu bytes\n",
             static_cast<unsigned long long>(device.registers[i].address),
             static_cast<unsigned long long>(device.registers[i].size));
    }

    for (uint32_t i = 0; i < device.interruptCount; ++i) {
      auto flags = device.interrupts[i].flags;
      debugf("    raises %u, %s triggered, active %s\n", device.interrupts[i].number,
             (flags & desktop::kInterruptLevel) ? "level" : "edge",
             (flags & desktop::kInterruptActiveLow) ? "low" : "high");
    }
  }

  // A device with no identifiers is one nothing could ever match, and the builder is supposed to
  // leave those out rather than put them in front of every driver that looks.
  for (auto device : devices) {
    if (device.identifiers.begin() == device.identifiers.end()) {
      debugf("  %.*s has no identifiers.\n", static_cast<int>(device.name.size()),
             device.name.data());
      return 1;
    }
  }

  // Looking up the first device's own first identifier has to find that device, since find answers
  // in table order and nothing before it can claim it.
  auto first = devices.node(0);
  auto identifier = *first.identifiers.begin();
  desktop::DeviceTable::Node found;
  if (!devices.find(identifier, found) || (found.index != first.index)) {
    debugf("Looking up %.*s did not find the device that claims it.\n",
           static_cast<int>(identifier.size()), identifier.data());
    return 1;
  }

  // And the reader refuses a blob that does not hold the table it says it does, rather than reading
  // past the end of what it was handed.
  desktop::DeviceTable truncated(base, sizeof(uint64_t));
  debugf("Reading the table out of eight bytes: %s.\n",
         desktop::deviceTableStatusMessage(truncated.status()));
  if (truncated.valid()) {
    return 1;
  }

  return 0;
}

// Exercises handle rights.
//
// A right belongs to the handle rather than to the object, so the same pageset is reachable one way
// through one handle and another way through another. handleDuplicate is the only way to make the
// weaker one, and what it will not do is the point: rights only ever travel downwards, so a handle
// is never the source of one that permits more than it does.
//
// The reservations here are what makes the address space case worth running. A VMAR handle takes
// the rights of the address space handle it was reserved through, so weakening an address space
// handle weakens everything built underneath it -- which is what makes handing one out a thing a
// program can afford to do.
static int useHandleRights() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kExtent = 4 * kPageSize;

  desktop::PagesetHandle pageset;
  auto error = desktop::base::pagesetCreate(kExtent, &pageset);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Everything the pageset handle carries except kWrite and kAlloc. Duplicating for exactly what
  // the original has is allowed and is the ordinary case; this asks for less.
  //
  // The rights are PagesetRights because the handle is a PagesetHandle, and the typed
  // handleDuplicate will not take any other kind's: desktop::ProcessRights::kCreateThread here does
  // not compile, which is the whole reason each kind has an enumeration of its own.
  desktop::PagesetHandle weak;
  constexpr auto kReadOnlyRights = desktop::PagesetRights::kDuplicate |
                                   desktop::PagesetRights::kTransfer |
                                   desktop::PagesetRights::kRead | desktop::PagesetRights::kExecute;

  error = desktop::base::handleDuplicate(pageset, kReadOnlyRights, &weak);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("handleDuplicate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Duplicated pageset %llu into %llu, without write or alloc.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(pageset)),
         static_cast<unsigned long long>(static_cast<uint64_t>(weak)));

  // Asking for what the original does not have. The original carries every right a pageset can, so
  // what makes this refusable is that the weak handle is the one being duplicated.
  desktop::PagesetHandle stronger;
  debugf("Duplicating the weak handle back up to writable: %ld.\n",
         static_cast<long>(desktop::base::handleDuplicate(
             weak, kReadOnlyRights | desktop::PagesetRights::kWrite, &stronger)));

  // A handle that may not be duplicated at all, made by duplicating one that may.
  desktop::PagesetHandle terminal;
  error = desktop::base::handleDuplicate(pageset, desktop::PagesetRights::kRead, &terminal);
  if (error == desktop::SystemCallError::kSuccess) {
    desktop::PagesetHandle again;
    debugf("Duplicating a handle that has no duplicate right: %ld.\n",
           static_cast<long>(
               desktop::base::handleDuplicate(terminal, desktop::PagesetRights::kRead, &again)));

    desktop::base::handleClose(terminal);
  }

  // Both handles name the one pageset, so this is refused for the rights it lacks rather than for
  // anything about what it names -- pagesetAlloc through the original works either side of it.
  debugf("Allocating through the weak handle: %ld, and through the original: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(weak, 0, kExtent)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 0, kExtent)));

  // Room for several mappings of the pageset, so that the one refused below is refused for its
  // rights and the one allowed has somewhere to go.
  uintptr_t reserved = 0;
  desktop::VmarHandle vmar;
  error = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, 4 * kExtent, &reserved, &vmar);

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Reserving somewhere to map it failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.size = kExtent;
  request.protection = static_cast<long>(desktop::MemoryPermissions::kRead);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = weak;

  // Read through the weak handle is allowed, and read and write is not. The VMAR is the same one in
  // both, so the only thing that differs is what the pageset handle permits.
  uintptr_t mapped = 0;
  debugf("Mapping the weak handle readable: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&request, &mapped)));

  desktop::VmarMapRequest rejected = request;
  rejected.protection = static_cast<long>(desktop::MemoryPermissions::kReadWrite);
  uintptr_t nowhere = 0;
  auto refused = desktop::base::vmarMap(&rejected, &nowhere);

  rejected.pageset = pageset;
  auto allowed = desktop::base::vmarMap(&rejected, &nowhere);
  debugf("Mapping it writable: %ld, and the original writable: %ld.\n", static_cast<long>(refused),
         static_cast<long>(allowed));

  // An address space handle that may not be used for executable memory. What it reserves inherits
  // that, so the refusal below comes from the VMAR handle rather than from the pageset -- which
  // carries kExecute throughout.
  desktop::AddressSpaceHandle restricted;
  error = desktop::base::handleDuplicate(
      desktop::kCurrentAddressSpace,
      desktop::AddressSpaceRights::kDuplicate | desktop::AddressSpaceRights::kRead |
          desktop::AddressSpaceRights::kWrite | desktop::AddressSpaceRights::kAlloc,
      &restricted);

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Duplicating the address space failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  uintptr_t inheritedStart = 0;
  desktop::VmarHandle inherited;
  error = desktop::base::vmarReserve(restricted, 2 * kExtent, &inheritedStart, &inherited);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Reserving through the restricted address space failed with %ld.\n",
           static_cast<long>(error));
    return 1;
  }

  desktop::VmarMapRequest executable{};
  executable.vmar = inherited;
  executable.size = kExtent;
  executable.protection = static_cast<long>(desktop::MemoryPermissions::kReadExecute);
  executable.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  executable.pageset = pageset;

  debugf("Mapping executable memory in a reservation that inherited no execute right: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&executable, &nowhere)));

  executable.protection = static_cast<long>(desktop::MemoryPermissions::kReadWrite);
  debugf("And mapping it writable in the same reservation: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&executable, &nowhere)));

  debugf("Closing them: %ld, %ld, %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(weak)),
         static_cast<long>(desktop::base::handleClose(pageset)),
         static_cast<long>(desktop::base::handleClose(inherited)),
         static_cast<long>(desktop::base::handleClose(restricted)),
         static_cast<long>(desktop::base::handleClose(vmar)));

  return 0;
}

// Exercises the reserved handles, which are the three constants naming what this process is already
// inside.
//
// What they will not do is the point. None of them occupies a handle table slot, so the three calls
// that need one refuse them, and duplicating is how a caller that means any of those gets a handle
// it can use -- which is the only thing the three system calls these replaced ever did.
static int useReservedHandles() {
  // kInvalid, which is EINVAL, which is 22. There is no reference to release.
  debugf("Closing the reserved handles: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(desktop::kCurrentProcess)),
         static_cast<long>(desktop::base::handleClose(desktop::kCurrentThread)),
         static_cast<long>(desktop::base::handleClose(desktop::kCurrentAddressSpace)));

  desktop::PortHandle port;
  desktop::ChannelHandle first;
  desktop::ChannelHandle second;
  auto error = desktop::base::portCreate(&port);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::channelCreate(&first, &second);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Preparing the reserved handle checks failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // The same refusal twice more. A binding is recorded against the handle it was made through and
  // a message moves a handle out of the sender's table, and neither is something a reserved value
  // can take part in.
  desktop::Handle sent = desktop::kCurrentProcess;
  debugf("Waiting on one, and sending one: %ld, %ld.\n",
         static_cast<long>(desktop::base::objectWaitAsync(desktop::kCurrentThread, port, 0, 0)),
         static_cast<long>(desktop::base::channelWrite(first, nullptr, 0, &sent, 1)));

  // What a caller that meant any of the three does instead. The duplicate is an ordinary handle, so
  // threadCreate takes it exactly as it takes kCurrentProcess -- and this one has to be closed.
  desktop::ProcessHandle self;
  error =
      desktop::base::handleDuplicate(desktop::kCurrentProcess, desktop::ProcessRights::kAll, &self);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Duplicating the reserved process handle failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Duplicated the reserved process handle into %llu, which closes with %ld.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(self)),
         static_cast<long>(desktop::base::handleClose(self)));

  // The one reserved handle that answers differently in each thread. Every thread of this process
  // reaches this with the same constant and is told a different number.
  uint64_t identifier = 0;
  error = desktop::base::threadGetId(desktop::kCurrentThread, &identifier);
  debugf("This thread is %llu, read through the reserved handle: %ld.\n",
         static_cast<unsigned long long>(identifier), static_cast<long>(error));

  desktop::base::handleClose(port);
  desktop::base::handleClose(first);
  desktop::base::handleClose(second);
  return 0;
}

// Waits for a single packet. portWait is vectored, and most of what is checked below is about one
// packet at a time, so this is what keeps those calls saying what they are checking.
static desktop::SystemCallError waitOne(desktop::PortHandle port, desktop::PortPacket &packet,
                                        int64_t timeout) {
  size_t count = 1;
  return desktop::base::portWait(port, &packet, &count, timeout);
}

// Exercises ports: the queue, the order packets come off it in, the two rights a port handle can
// carry, and the bound on how many packets one holds.
//
// Everything here is one thread, so the port is never empty when a packet is expected. The waits
// that do block are the ones with a timeout on an empty port, which is the case that runs the whole
// of the machinery: the thread is descheduled and the timer is what brings it back.
static int usePort() {
  desktop::PortHandle port;
  auto error = desktop::base::portCreate(&port);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("portCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created port %llu.\n", static_cast<unsigned long long>(static_cast<uint64_t>(port)));

  // Three packets in, three out. The keys are the kernel's to carry and nobody's to interpret, so
  // what the order below shows is the queue rather than anything about the values.
  for (uintptr_t key = 1; key <= 3; ++key) {
    desktop::PortPacket packet{};
    packet.key = key;
    packet.type = desktop::PortPacket::Type::kUser;

    error = desktop::base::portSend(port, &packet);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("portSend failed with %ld.\n", static_cast<long>(error));
      return 1;
    }
  }

  for (int i = 0; i < 3; ++i) {
    desktop::PortPacket received{};
    error = waitOne(port, received, -1);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("portWait failed with %ld.\n", static_cast<long>(error));
      return 1;
    }

    debugf("Received key %llu, type %lu.\n", static_cast<unsigned long long>(received.key),
           static_cast<unsigned long>(received.type));
  }

  // Several at once, which is what a waiter with a queue in front of it does: the call waits for
  // the first and then takes whatever else is already there, so collecting five costs one call
  // rather than five. Asking for more than are queued is answered with what there is.
  for (uintptr_t key = 10; key < 15; ++key) {
    desktop::PortPacket packet{};
    packet.key = key;
    packet.type = desktop::PortPacket::Type::kUser;

    error = desktop::base::portSend(port, &packet);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("portSend failed with %ld.\n", static_cast<long>(error));
      return 1;
    }
  }

  desktop::PortPacket batch[8]{};
  size_t batched = 8;
  error = desktop::base::portWait(port, batch, &batched, -1);
  debugf("Asking for 8 packets with 5 queued: %ld, got %llu.\n", static_cast<long>(error),
         static_cast<unsigned long long>(batched));

  // Room for nothing is refused rather than waited on: a call with nowhere to put a packet could
  // never report one. kInvalid is EINVAL, which is 22.
  size_t none = 0;
  debugf("Asking for no packets at all: %ld.\n",
         static_cast<long>(desktop::base::portWait(port, batch, &none, 0)));

  // Nothing is queued now. A timeout of zero takes what is there and does not wait, so this returns
  // straight away with kNotReady, which is EAGAIN, which is 11.
  desktop::PortPacket nothing{};
  debugf("Polling an empty port: %ld.\n", static_cast<long>(waitOne(port, nothing, 0)));

  // The same on an empty port with a timeout, which really does block: the thread is descheduled
  // and woken by its timer. The elapsed time is the evidence that it waited rather than returning.
  timespec before;
  timespec after;
  clock_gettime(CLOCK_MONOTONIC, &before);
  auto timedOut = waitOne(port, nothing, 50000);
  clock_gettime(CLOCK_MONOTONIC, &after);

  auto elapsed =
      ((after.tv_sec - before.tv_sec) * 1000000ll) + ((after.tv_nsec - before.tv_nsec) / 1000ll);
  debugf("Waiting 50000 microseconds for a packet nobody sent: %ld, after %lld.\n",
         static_cast<long>(timedOut), static_cast<long long>(elapsed));

  // And that the wait above gave back what it took to make it. A port is a counting object, and a
  // wait registers for one of the count before it blocks; a timeout that kept it would leave this
  // packet unreported and every packet after it one behind.
  desktop::PortPacket afterTimeout{};
  afterTimeout.key = 99;
  auto sent = desktop::base::portSend(port, &afterTimeout);
  desktop::PortPacket recovered{};
  auto took = waitOne(port, recovered, 0);
  debugf("Sending one after the timeout -- send: %ld, take: %ld, key %lld.\n",
         static_cast<long>(sent), static_cast<long>(took), static_cast<long long>(recovered.key));

  // Every type but kUser belongs to the kernel, and a program that sends one is refused rather than
  // being able to forge a packet a waiter would trust. kInvalid is EINVAL, which is 22.
  desktop::PortPacket forged{};
  forged.key = 4;
  forged.type = desktop::PortPacket::Type::kChannel;
  debugf("Sending a packet the kernel reserves: %ld.\n",
         static_cast<long>(desktop::base::portSend(port, &forged)));

  // The two halves of what a port handle permits, each handed out without the other. This is what a
  // server does with a port: it keeps the one that can wait and gives away ones that can only send.
  desktop::PortHandle sender;
  desktop::PortHandle waiter;
  error = desktop::base::handleDuplicate(port, desktop::PortRights::kSend, &sender);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::handleDuplicate(port, desktop::PortRights::kWait, &waiter);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("handleDuplicate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::PortPacket packet{};
  packet.key = 5;
  packet.type = desktop::PortPacket::Type::kUser;

  // Sending through the send handle works and waiting on it does not, and the other way round for
  // the wait handle. All three handles name the one port, so the only thing that differs is what
  // each of them permits. kAccess is EFAULT, which is 14.
  debugf("Through the send handle -- send: %ld, wait: %ld.\n",
         static_cast<long>(desktop::base::portSend(sender, &packet)),
         static_cast<long>(waitOne(sender, nothing, 0)));

  debugf("Through the wait handle -- send: %ld, wait: %ld.\n",
         static_cast<long>(desktop::base::portSend(waiter, &packet)),
         static_cast<long>(waitOne(waiter, nothing, 0)));

  // Filling it. A port holds a bounded number of packets, so a sender that outruns its reader is
  // told so instead of spending the kernel's memory; the count is the kernel's and is not part of
  // the interface, which is why this looks for the refusal rather than expecting a number.
  int queued = 1;
  for (;;) {
    packet.key = static_cast<uintptr_t>(queued) + 5;
    error = desktop::base::portSend(port, &packet);
    if (error != desktop::SystemCallError::kSuccess) {
      break;
    }

    ++queued;
  }

  debugf("Filling the port: %d packets queued, then %ld.\n", queued, static_cast<long>(error));

  // Room again once something has been taken off, which is what makes a full port a state the
  // sender can act on rather than a failure.
  desktop::PortPacket drained{};
  debugf("Taking one off: %ld, key %llu. Sending again: %ld.\n",
         static_cast<long>(waitOne(port, drained, -1)),
         static_cast<unsigned long long>(drained.key),
         static_cast<long>(desktop::base::portSend(port, &packet)));

  // The packets still queued go with the port, which goes when the last handle naming it does.
  debugf("Closing them: %ld, %ld, %ld.\n", static_cast<long>(desktop::base::handleClose(sender)),
         static_cast<long>(desktop::base::handleClose(waiter)),
         static_cast<long>(desktop::base::handleClose(port)));

  return 0;
}

// Exercises channels: the queue at each end, the bound on it, the rights a channel handle can
// carry, and the thing a channel has that a port does not -- a message that carries handles, which
// leave the sender's table and arrive in the receiver's.
//
// Everything here is one process holding both ends, so what a handle transfer moves is a handle
// rather than an object between address spaces. That is the whole of the mechanism either way: the
// receiving table is the one the call was made against, and holding both ends only makes the two
// halves visible in one place.
static int useChannel() {
  desktop::ChannelHandle first;
  desktop::ChannelHandle second;
  auto error = desktop::base::channelCreate(&first, &second);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("channelCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created channel ends %llu and %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(first)),
         static_cast<unsigned long long>(static_cast<uint64_t>(second)));

  // One message each way. A channel is bi-directional, so the two ends differ in nothing but which
  // queue each of them reads.
  const char question[] = "Are you there?";
  const char answer[] = "Yes.";

  char buffer[64];
  size_t size = sizeof(buffer);
  size_t handles = 0;

  error = desktop::base::channelWrite(first, question, sizeof(question), nullptr, 0);
  auto received = desktop::base::channelRead(second, buffer, &size, nullptr, &handles);
  debugf("Wrote %ld, read %ld: %llu bytes, \"%s\".\n", static_cast<long>(error),
         static_cast<long>(received), static_cast<unsigned long long>(size), buffer);

  size = sizeof(buffer);
  error = desktop::base::channelWrite(second, answer, sizeof(answer), nullptr, 0);
  received = desktop::base::channelRead(first, buffer, &size, nullptr, &handles);
  debugf("And back the other way -- wrote %ld, read %ld: %llu bytes, \"%s\".\n",
         static_cast<long>(error), static_cast<long>(received),
         static_cast<unsigned long long>(size), buffer);

  // A message with nothing in it. Neither a payload nor a handle is required, so this is a message
  // whose whole content is that it arrived.
  size = 0;
  handles = 0;
  error = desktop::base::channelWrite(first, nullptr, 0, nullptr, 0);
  received = desktop::base::channelRead(second, nullptr, &size, nullptr, &handles);
  debugf("An empty message -- wrote %ld, read %ld: %llu bytes, %llu handles.\n",
         static_cast<long>(error), static_cast<long>(received),
         static_cast<unsigned long long>(size), static_cast<unsigned long long>(handles));

  // Three in, three out. Messages keep their boundaries and their order: what comes back is the
  // third write rather than the tail of one long stream.
  for (char tag = '1'; tag <= '3'; ++tag) {
    char message[] = {'m', 'e', 's', 's', 'a', 'g', 'e', ' ', tag, '\0'};
    if (desktop::base::channelWrite(first, message, sizeof(message), nullptr, 0) !=
        desktop::SystemCallError::kSuccess) {
      debugf("channelWrite failed while queueing.\n");
      return 1;
    }
  }

  for (int i = 0; i < 3; ++i) {
    size = sizeof(buffer);
    handles = 0;
    received = desktop::base::channelRead(second, buffer, &size, nullptr, &handles);
    debugf("Read %ld: \"%s\".\n", static_cast<long>(received), buffer);
  }

  // Nothing queued now, and the other end is still open, so this is nothing yet rather than nobody
  // left. kNotReady is EAGAIN, which is 11.
  size = sizeof(buffer);
  handles = 0;
  debugf("Reading an empty channel: %ld.\n",
         static_cast<long>(desktop::base::channelRead(second, buffer, &size, nullptr, &handles)));

  // Partial reads are not allowed, so a buffer that is too small leaves the message where it is and
  // is told what reading it would take. kOutOfBounds is ERANGE, which is 34.
  const char large[] = "This one does not fit in four bytes.";
  error = desktop::base::channelWrite(first, large, sizeof(large), nullptr, 0);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Writing the large channel message failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  size = 4;
  handles = 0;
  received = desktop::base::channelRead(second, buffer, &size, nullptr, &handles);
  debugf("Wrote %llu bytes and offered 4: %ld, needs %llu bytes and %llu handles.\n",
         static_cast<unsigned long long>(sizeof(large)), static_cast<long>(received),
         static_cast<unsigned long long>(size), static_cast<unsigned long long>(handles));

  // The message survived the refusal, so asking again with what it asked for reads it.
  received = desktop::base::channelRead(second, buffer, &size, nullptr, &handles);
  debugf("Asking again with %llu: %ld, \"%s\".\n", static_cast<unsigned long long>(sizeof(large)),
         static_cast<long>(received), buffer);

  // The two limits the interface states. Neither pointer is looked at, because a request outside
  // the limits is refused before anything is read. kInvalid is EINVAL, which is 22.
  desktop::Handle none[1] = {};
  debugf("Writing 65537 bytes: %ld. Writing 65 handles: %ld.\n",
         static_cast<long>(desktop::base::channelWrite(first, buffer, 65537, nullptr, 0)),
         static_cast<long>(desktop::base::channelWrite(first, nullptr, 0, none, 65)));

  // A handle in a message. The pageset goes in the sender's message and comes out of the receiver's
  // read, and the value it had here is not a name for anything afterwards.
  desktop::PagesetHandle pageset;
  error = desktop::base::pagesetCreate(0x1000, &pageset);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::Handle carried[1] = {pageset};
  error = desktop::base::channelWrite(first, nullptr, 0, carried, 1);

  desktop::HandleInfo delivered[4] = {};
  size = 0;
  handles = 4;
  received = desktop::base::channelRead(second, nullptr, &size, delivered, &handles);
  debugf("Sent pageset %llu: %ld. Read %ld: %llu handle(s), arriving as %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(pageset)), static_cast<long>(error),
         static_cast<long>(received), static_cast<unsigned long long>(handles),
         static_cast<unsigned long long>(static_cast<uint64_t>(delivered[0].handle)));

  // What the read said the handle names and permits, which is the only place those answers appear:
  // nothing a receiver can call afterwards reports either. kPageset is 3, and every pageset right
  // is 0x7f.
  debugf("It names type %lu and permits %#llx.\n", static_cast<unsigned long>(delivered[0].type),
         static_cast<unsigned long long>(static_cast<uint64_t>(delivered[0].rights)));

  // What the sender gave up and what the receiver got. The old value names nothing, which is
  // kBadFile -- 9 -- and the new one still names the pageset, which is what allocating into it
  // shows.
  auto arrived = desktop::PagesetHandle(static_cast<uint64_t>(delivered[0].handle));
  debugf("Closing the handle that was sent: %ld. Allocating through the one that arrived: %ld.\n",
         static_cast<long>(desktop::base::handleClose(pageset)),
         static_cast<long>(desktop::base::pagesetAlloc(arrived, 0, 0x1000)));

  // Rights belong to the handle rather than to what it names, so a weaker duplicate arrives weaker.
  // Read and transfer and nothing else is 0x0a.
  desktop::PagesetHandle narrowed;
  error = desktop::base::handleDuplicate(
      arrived, desktop::PagesetRights::kRead | desktop::PagesetRights::kTransfer, &narrowed);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("handleDuplicate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  carried[0] = narrowed;
  error = desktop::base::channelWrite(first, nullptr, 0, carried, 1);
  size = 0;
  handles = 4;
  received = desktop::base::channelRead(second, nullptr, &size, delivered, &handles);
  debugf("A weaker duplicate sent %ld and read %ld, naming type %lu and permitting %#llx.\n",
         static_cast<long>(error), static_cast<long>(received),
         static_cast<unsigned long>(delivered[0].type),
         static_cast<unsigned long long>(static_cast<uint64_t>(delivered[0].rights)));

  debugf("Closing what it arrived as: %ld.\n",
         static_cast<long>(desktop::base::handleClose(delivered[0].handle)));

  // A handle without the transfer right cannot leave, and the refusal costs the sender nothing:
  // the handle is still here to be closed afterwards. kAccess is EFAULT, which is 14.
  desktop::PagesetHandle untransferable;
  error = desktop::base::handleDuplicate(
      arrived, desktop::PagesetRights::kAll & ~desktop::PagesetRights::kTransfer, &untransferable);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("handleDuplicate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  carried[0] = untransferable;
  debugf("Sending a handle without the transfer right: %ld. Closing it afterwards: %ld.\n",
         static_cast<long>(desktop::base::channelWrite(first, nullptr, 0, carried, 1)),
         static_cast<long>(desktop::base::handleClose(untransferable)));

  // Neither end of a channel may be sent through it. The message would hold a reference to an end
  // whose queue holds the message, and nothing would ever release either.
  desktop::Handle ends[1] = {first};
  auto ownEnd = desktop::base::channelWrite(first, nullptr, 0, ends, 1);

  ends[0] = second;
  auto farEnd = desktop::base::channelWrite(first, nullptr, 0, ends, 1);
  debugf("Sending a channel its own end: %ld. Sending it the far end: %ld.\n",
         static_cast<long>(ownEnd), static_cast<long>(farEnd));

  // The same handle twice, which would free one table slot twice.
  desktop::Handle twice[2] = {arrived, arrived};
  debugf("Sending one handle twice: %ld.\n",
         static_cast<long>(desktop::base::channelWrite(first, nullptr, 0, twice, 2)));

  debugf("Closing the pageset that never left: %ld.\n",
         static_cast<long>(desktop::base::handleClose(arrived)));

  // The two halves of what a channel handle permits, each handed out without the other. This is
  // what a server does with a channel it has accepted: it keeps what it needs and gives away an end
  // that can only talk in one direction.
  desktop::ChannelHandle readOnly;
  desktop::ChannelHandle writeOnly;
  error = desktop::base::handleDuplicate(first, desktop::ChannelRights::kRead, &readOnly);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::handleDuplicate(first, desktop::ChannelRights::kWrite, &writeOnly);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("handleDuplicate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  size = sizeof(buffer);
  handles = 0;
  debugf("Through the read handle -- write: %ld, read: %ld.\n",
         static_cast<long>(desktop::base::channelWrite(readOnly, nullptr, 0, nullptr, 0)),
         static_cast<long>(desktop::base::channelRead(readOnly, buffer, &size, nullptr, &handles)));

  size = sizeof(buffer);
  handles = 0;
  debugf(
      "Through the write handle -- write: %ld, read: %ld.\n",
      static_cast<long>(desktop::base::channelWrite(writeOnly, nullptr, 0, nullptr, 0)),
      static_cast<long>(desktop::base::channelRead(writeOnly, buffer, &size, nullptr, &handles)));

  // Filling one end. A channel holds a bounded number of messages, so a writer that outruns its
  // reader is told so instead of spending the kernel's memory; the count is the kernel's and is not
  // part of the interface, which is why this looks for the refusal rather than expecting a number.
  int queued = 0;
  for (;;) {
    error = desktop::base::channelWrite(first, &queued, sizeof(queued), nullptr, 0);
    if (error != desktop::SystemCallError::kSuccess) {
      break;
    }

    ++queued;
  }

  debugf("Filling one end: %d messages queued, then %ld.\n", queued, static_cast<long>(error));

  // Room again once something has been taken off, which is what makes a full channel a state the
  // writer can act on rather than a failure.
  size = sizeof(buffer);
  handles = 0;
  debugf("Taking one off: %ld. Writing again: %ld.\n",
         static_cast<long>(desktop::base::channelRead(second, buffer, &size, nullptr, &handles)),
         static_cast<long>(desktop::base::channelWrite(first, nullptr, 0, nullptr, 0)));

  debugf("Closing them: %ld, %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(readOnly)),
         static_cast<long>(desktop::base::handleClose(writeOnly)),
         static_cast<long>(desktop::base::handleClose(first)),
         static_cast<long>(desktop::base::handleClose(second)));

  // What happens to the end that is left. A fresh channel, because the one above is full of
  // messages nobody is going to read.
  desktop::ChannelHandle survivor;
  desktop::ChannelHandle doomed;
  error = desktop::base::channelCreate(&survivor, &doomed);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("channelCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  const char farewell[] = "Last words.";
  error = desktop::base::channelWrite(doomed, farewell, sizeof(farewell), nullptr, 0);
  debugf("Wrote %ld, then closed the far end: %ld.\n", static_cast<long>(error),
         static_cast<long>(desktop::base::handleClose(doomed)));

  // What was already written is still there to be read. Only once it has all been taken does the
  // channel say there is nobody left, which is kNotFound -- ENOENT, which is 2.
  size = sizeof(buffer);
  handles = 0;
  received = desktop::base::channelRead(survivor, buffer, &size, nullptr, &handles);
  debugf("Reading what it left: %ld, \"%s\".\n", static_cast<long>(received), buffer);

  size = sizeof(buffer);
  handles = 0;
  debugf("Reading again: %ld. Writing to nobody: %ld.\n",
         static_cast<long>(desktop::base::channelRead(survivor, buffer, &size, nullptr, &handles)),
         static_cast<long>(desktop::base::channelWrite(survivor, nullptr, 0, nullptr, 0)));

  debugf("Closing the survivor: %ld.\n", static_cast<long>(desktop::base::handleClose(survivor)));

  return 0;
}

// Waits for a timer without blocking the executor's other coroutines.
static desktop::base::Task awaitTimer(desktop::base::Executor &executor, desktop::TimerHandle timer,
                                      int *finished) {
  auto status = co_await desktop::base::Awaitable(executor, timer);
  debugf("  the timer coroutine woke: %ld.\n", static_cast<long>(status));

  if (++*finished == 2) {
    executor.stop();
  }
}

static desktop::base::Task awaitChannel(desktop::base::Executor &executor,
                                        desktop::ChannelHandle channel, int *finished) {
  auto status = co_await desktop::base::Awaitable(executor, channel);

  // Read until the channel says there is nothing left, because a packet says it is worth looking
  // rather than that something is certainly there.
  int read = 0;
  for (;;) {
    char buffer = 0;
    size_t size = sizeof(buffer);
    size_t handles = 0;
    if (desktop::base::channelRead(channel, &buffer, &size, nullptr, &handles) !=
        desktop::SystemCallError::kSuccess) {
      break;
    }

    ++read;
  }

  debugf("  the channel coroutine woke: %ld, and read %d.\n", static_cast<long>(status), read);

  if (++*finished == 2) {
    executor.stop();
  }
}

static int useExecutor() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    debugf("The executor has no port.\n");
    return 1;
  }

  desktop::TimerHandle timer;
  desktop::ChannelHandle first;
  desktop::ChannelHandle second;

  auto error = desktop::base::timerCreate(&timer);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::channelCreate(&first, &second);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Setting up for the executor failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  int finished = 0;
  executor.spawn(awaitTimer(executor, timer, &finished));
  executor.spawn(awaitChannel(executor, first, &finished));

  // Neither has run yet: spawning queues a task rather than starting it, so both are waiting for
  // the loop below rather than for whichever of them was written first.
  desktop::base::timerSet(timer, desktop::kSystemCallTimerRelative, 30000, 0);

  char message = 'x';
  desktop::base::channelWrite(second, &message, sizeof(message), nullptr, 0);

  debugf("Running two coroutines on one thread:\n");
  executor.run();
  debugf("Both finished: %d.\n", finished);

  debugf("Closing them: %ld, %ld, %ld.\n", static_cast<long>(desktop::base::handleClose(timer)),
         static_cast<long>(desktop::base::handleClose(first)),
         static_cast<long>(desktop::base::handleClose(second)));

  return 0;
}

struct SortAbandoned : std::runtime_error {
  explicit SortAbandoned(const char *reason) : std::runtime_error(reason) {}
};

// Thrown from inside qsort, which is C and has no landing pad of its own.
static int abandonCompare(const void *, const void *) { throw SortAbandoned("comparator gave up"); }

// Exercises the RPC envelope and the generated interface description over a real channel: a header
// and a Cap'n Proto payload written as one message, with a handle travelling beside them in the
// channel's handle array rather than inside the payload.
//
// The identifier, the ordinal and the handle marshalling all come from tools/capnpc-desktop.py
// reading testservice.capnp, so nothing here writes down a number the schema already knows.
static int useRpcEnvelope() {
  using namespace desktop::base::rpc;
  using TestService = desktop::rpc::TestService;

  constexpr uint64_t kTestServiceInterface = TestService::kInterfaceId;

  desktop::ChannelHandle client;
  desktop::ChannelHandle server;
  if (auto error = desktop::base::channelCreate(&client, &server);
      error != desktop::SystemCallError::kSuccess) {
    debugf("channelCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::PagesetHandle pageset;
  if (auto error = desktop::base::pagesetCreate(0x1000, &pageset);
      error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // A reply carrying attach's results. The pageset does not go in the payload: put writes a marker
  // into the field the schema marked as a handle and appends the handle itself to the array the
  // channel will move.
  capnp::MallocMessageBuilder builder;
  auto results = builder.initRoot<::TestService::AttachResults>();
  results.setSize(0x1000);

  desktop::Handle carried[4] = {};
  size_t carriedCount = 0;
  TestService::AttachResultsHandles outgoing = {pageset};
  outgoing.put(results, carried, carriedCount);

  auto flat = capnp::messageToFlatArray(builder);
  auto payloadSize = flat.size() * sizeof(capnp::word);

  // Eight byte aligned, so the payload sits word aligned behind the header. That is what capnp
  // requires of anything it reads, and the buffer's alignment is the only place it can come from.
  alignas(8) uint8_t message[1024];
  if (sizeof(MessageHeader) + payloadSize > sizeof(message)) {
    debugf("the exercise message does not fit in %zu bytes.\n", sizeof(message));
    return 1;
  }

  MessageHeader sent = {};
  sent.magic = kMagic;
  sent.txid = 1;
  sent.interfaceId = kTestServiceInterface;
  sent.ordinal = static_cast<uint16_t>(TestService::Method::kAttach);
  sent.kind = MessageKind::kReply;
  sent.flags = MessageFlags::kNone;

  memcpy(message, &sent, sizeof(sent));
  memcpy(message + sizeof(sent), flat.begin(), payloadSize);

  auto written = desktop::base::channelWrite(client, message, sizeof(sent) + payloadSize, carried,
                                             carriedCount);

  alignas(8) uint8_t received[1024];
  desktop::HandleInfo delivered[4] = {};
  size_t receivedSize = sizeof(received);
  size_t receivedHandles = 4;
  auto read =
      desktop::base::channelRead(server, received, &receivedSize, delivered, &receivedHandles);

  debugf("An envelope wrote %ld and read %ld: %llu bytes and %llu handle(s).\n",
         static_cast<long>(written), static_cast<long>(read),
         static_cast<unsigned long long>(receivedSize),
         static_cast<unsigned long long>(receivedHandles));

  MessageHeader header = {};
  auto valid = readHeader(received, receivedSize, kTestServiceInterface, header);

  debugf("  its header is %s: transaction %lu, method \"%s\", kind %d.\n",
         valid == HeaderError::kValid ? "good" : "bad", static_cast<unsigned long>(header.txid),
         TestService::methodName(header.ordinal), static_cast<int>(header.kind));

  // The payload begins where the header ends, word aligned because the buffer was.
  capnp::FlatArrayMessageReader reader(
      kj::arrayPtr(reinterpret_cast<const capnp::word *>(received + sizeof(header)),
                   (receivedSize - sizeof(header)) / sizeof(capnp::word)));
  auto body = reader.getRoot<::TestService::AttachResults>();

  // take reads the marker, takes the handle the channel delivered, and checks it names a pageset
  // rather than whatever the far end happened to send.
  TestService::AttachResultsHandles incoming;
  auto handles = incoming.take(body, delivered, receivedHandles);

  debugf("  its payload reads size %llu, and its handle came back %s as %llu.\n",
         static_cast<unsigned long long>(body.getSize()),
         handles == HandleError::kValid ? "checked" : "refused",
         static_cast<unsigned long long>(static_cast<uint64_t>(incoming.pages)));

  debugf("  allocating through the pageset that arrived: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(incoming.pages, 0, 0x1000)));

  // A handle of the wrong kind, which is what a peer speaking a different build of the interface
  // sends. The marker says a handle is there and one is, so only the kind catches it.
  desktop::HandleInfo mistyped[1] = {};
  mistyped[0].handle = delivered[0].handle;
  mistyped[0].type = desktop::ObjectType::kChannel;
  mistyped[0].rights = delivered[0].rights;

  TestService::AttachResultsHandles refused;
  debugf("  a handle naming the wrong kind is %d, and one nobody claimed is %d.\n",
         static_cast<int>(refused.take(body, mistyped, 1)),
         static_cast<int>(refused.take(body, delivered, 2)));

  // What a receiver refuses before believing any of the above. Each of these is something a sender
  // on the far end of a channel can put there, so each has to be an answer rather than a crash.
  MessageHeader ignored = {};
  auto damaged = sent;
  damaged.magic = kMagic + 1;
  debugf("  a wrong magic is %d, a short message is %d, another interface is %d,\n",
         static_cast<int>(readHeader(&damaged, sizeof(damaged), kTestServiceInterface, ignored)),
         static_cast<int>(readHeader(&sent, sizeof(sent) - 1, kTestServiceInterface, ignored)),
         static_cast<int>(readHeader(&sent, sizeof(sent), kTestServiceInterface + 1, ignored)));

  damaged = sent;
  damaged.kind = static_cast<MessageKind>(9);
  auto untracked = sent;
  untracked.txid = 0;
  debugf(
      "  an unknown kind is %d, and a call without a transaction is %d.\n",
      static_cast<int>(readHeader(&damaged, sizeof(damaged), kTestServiceInterface, ignored)),
      static_cast<int>(readHeader(&untracked, sizeof(untracked), kTestServiceInterface, ignored)));

  debugf("  closing the pageset that arrived: %ld, and both ends: %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(incoming.pages)),
         static_cast<long>(desktop::base::handleClose(client)),
         static_cast<long>(desktop::base::handleClose(server)));

  return 0;
}

// The service half of the RPC exercise.
//
// One override per method it answers. forget is deliberately left alone, so that what an
// unimplemented method does is the generated default rather than something written here.
//
// A handler owns the call it was given and may wait for anything it likes without stopping the loop
// that read it. Both of these answer immediately, which the coroutine handles by running to
// completion on the loop's own stack.
class TestServiceImplementation : public desktop::rpc::TestService::Service {
public:
  desktop::base::rpc::Handled describe(DescribeContext context) override {
    auto detail = context.params().getDetail();

    auto sample = context.results().initSample();
    sample.setCount(static_cast<uint32_t>(detail.size()));
    sample.setName(detail);
    sample.setKind(Sample::Kind::LOUD);
    sample.getPayload().setText("in the union");
    auto values = sample.initValues(3);
    values.set(0, 1);
    values.set(1, 1ull << 32);
    values.set(2, ~0ull);

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled attach(AttachContext context) override {
    auto size = 0x1000 * context.params().getName().size();

    // Two pages, so the caller can allocate a second one after the reply has gone and show that
    // the handle it took out is still its own.
    desktop::PagesetHandle pageset;
    if (auto error = desktop::base::pagesetCreate(0x2000, &pageset);
        error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    context.results().setSize(size);

    // The pageset is named here rather than written into the payload. Sending is what turns it
    // into a marker and a handle in the channel's array.
    context.handles.pages = pageset;

    context.reply();
    co_return;
  }
};

// The caller half. Runs on the same executor as the service, which is what makes this one thread
// doing both rather than two talking past each other.
static desktop::base::Task testServiceClient(desktop::base::Executor &executor,
                                             desktop::rpc::TestService::Client testService,
                                             int &failures) {
  desktop::PagesetHandle kept;

  {
    auto request = testService.describeRequest();
    request.setDetail("a call and its reply");

    auto response = co_await request.send();
    if (!response.ok()) {
      debugf("  describe failed with %ld.\n", static_cast<long>(response.status()));
      ++failures;
    } else {
      auto sample = response.results().getSample();
      auto values = sample.getValues();
      if (sample.getCount() != strlen("a call and its reply") ||
          strcmp(sample.getName().cStr(), "a call and its reply") ||
          sample.getKind() != Sample::Kind::LOUD || values.size() != 3 || values[0] != 1 ||
          values[1] != (1ull << 32) || values[2] != ~0ull || !sample.getPayload().isText() ||
          strcmp(sample.getPayload().getText().cStr(), "in the union")) {
        desktop::base::logError("RPC describe did not preserve the encoded fields.");
        ++failures;
      }
    }
  }

  {
    auto request = testService.attachRequest();
    request.setName("four");

    auto response = co_await request.send();
    if (!response.ok()) {
      debugf("  attach failed with %ld.\n", static_cast<long>(response.status()));
      ++failures;
    } else {
      // ok() already means the handle arrived and named a pageset. There is nothing here to check
      // and no way to have forgotten to.
      debugf("  attach answered size %llu, and allocating through its handle: %ld.\n",
             static_cast<unsigned long long>(response.results().getSize()),
             static_cast<long>(desktop::base::pagesetAlloc(response.handles.pages, 0, 0x1000)));

      kept = response.handles.pages;
    }
  }

  // A handle taken out of a reply has to outlive the reply. Whoever asked for it is holding it now,
  // and the reply going out of scope is not a reason for it to stop working.
  debugf("  the pageset still allocates once the reply has gone: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(kept, 0x1000, 0x1000)));

  desktop::base::handleClose(kept);

  // A method the service does not implement. The generated default answers rather than the service
  // author having written anything, and it cannot be described in the shape forget's results were
  // declared in, so it comes back as a status.
  {
    auto request = testService.forgetRequest();

    auto response = co_await request.send();
    debugf("  a method the service does not implement answered %ld.\n",
           static_cast<long>(response.status()));
  }

  executor.stop();
}

// A caller the Client cannot be: one that sends a payload no encoder would produce.
//
// Raw rather than through Client, because Client encodes with capnp and what has to be tested here
// is bytes that never came from capnp at all. The handler builds a reader over them, that throws,
// and Handled turns the throw into an error reply. A service a client can stop by writing nonsense
// at it is not a service, and this is the test of that claim.
static desktop::base::Task rpcNonsense(desktop::base::Executor &executor,
                                       desktop::ChannelHandle end, int &failures) {
  using namespace desktop::base::rpc;
  using TestService = desktop::rpc::TestService;

  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = 0x5eed;
  header.interfaceId = TestService::kInterfaceId;
  header.ordinal = static_cast<uint16_t>(TestService::Method::kDescribe);
  header.kind = MessageKind::kCall;

  // Exercise both decoding boundaries: a truncated segment and an out-of-bounds root pointer.
  // The root declares one pointer field so decoding must validate a nonempty object.
  const uint64_t payloads[][2] = {{100ull << 32, 0}, {1ull << 32, (1ull << 48) | 0x0ffffffcull}};
  for (const auto &payload : payloads) {
    alignas(8) uint8_t nonsense[sizeof(header) + sizeof(payload)] = {};
    memcpy(nonsense, &header, sizeof(header));
    memcpy(nonsense + sizeof(header), payload, sizeof(payload));
    if (desktop::base::channelWrite(end, nonsense, sizeof(nonsense), nullptr, 0) !=
        desktop::SystemCallError::kSuccess) {
      ++failures;
      break;
    }

    Message reply;
    for (;;) {
      auto status = reply.receive(end);
      if (status == desktop::SystemCallError::kSuccess) {
        break;
      }
      if (status != desktop::SystemCallError::kNotReady) {
        desktop::base::logError("RPC malformed-payload reply failed: %ld.",
                                static_cast<long>(status));
        ++failures;
        executor.stop();
        co_return;
      }
      co_await desktop::base::Awaitable(executor, end);
    }

    if (reply.validate(TestService::kInterfaceId) != HeaderError::kValid ||
        reply.header().kind != MessageKind::kReply ||
        !has(reply.header().flags, MessageFlags::kError) ||
        reply.header().status != static_cast<int32_t>(desktop::SystemCallError::kInvalid) ||
        reply.header().txid != header.txid || reply.header().ordinal != header.ordinal) {
      desktop::base::logError("RPC malformed payload %#lx returned status %d, transaction %#lx.",
                              static_cast<unsigned long>(header.txid), reply.header().status,
                              static_cast<unsigned long>(reply.header().txid));
      ++failures;
    }
    ++header.txid;
  }

  executor.stop();
}

// Exercises the RPC runtime end to end: a service and a caller on one executor, a call with a
// reply, a call whose reply carries a handle, and the two failures a caller can provoke.
static int useRpc() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    debugf("the RPC exercise could not create an executor.\n");
    return 1;
  }

  desktop::ChannelHandle clientEnd;
  desktop::ChannelHandle serverEnd;
  if (auto error = desktop::base::channelCreate(&clientEnd, &serverEnd);
      error != desktop::SystemCallError::kSuccess) {
    debugf("channelCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("An RPC over a channel:\n");

  int failures = 0;
  TestServiceImplementation service;
  desktop::rpc::TestService::Server server(executor, serverEnd, service);

  desktop::base::rpc::Client transport(executor, clientEnd,
                                       desktop::rpc::TestService::kInterfaceId);
  desktop::rpc::TestService::Client testService(transport);

  server.start();
  transport.start();
  executor.spawn(testServiceClient(executor, testService, failures));

  executor.run();

  debugf("  closing both ends: %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(clientEnd)),
         static_cast<long>(desktop::base::handleClose(serverEnd)));

  return failures;
}

// The same service asked a question no encoder would ask it.
//
// Its own executor and its own channel, rather than a second turn on the ones above: a Server's
// loop is a detached coroutine holding a reference to it, so the two cannot share an executor
// unless they also share a lifetime. Nothing reads the caller's end here but the probe itself.
static int useRpcNonsense() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    debugf("the RPC failure exercise could not create an executor.\n");
    return 1;
  }

  desktop::ChannelHandle clientEnd;
  desktop::ChannelHandle serverEnd;
  if (auto error = desktop::base::channelCreate(&clientEnd, &serverEnd);
      error != desktop::SystemCallError::kSuccess) {
    debugf("channelCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  int failures = 0;
  TestServiceImplementation service;
  desktop::rpc::TestService::Server server(executor, serverEnd, service);

  server.start();
  executor.spawn(rpcNonsense(executor, clientEnd, failures));

  executor.run();

  desktop::base::handleClose(clientEnd);
  desktop::base::handleClose(serverEnd);

  return failures;
}

// Opens a name on the service registry this process was created holding, and hands back the
// channel.
//
// Its own executor and its own transport, like the RPC exercises above and for the same reason: a
// Client's reader is a detached coroutine holding a reference to it, so the two have to be torn
// down together. That makes this the unit of one conversation, which is what asking a service
// registry for something is.
static desktop::base::Task openClient(desktop::base::Executor &executor,
                                      desktop::rpc::ServiceRegistry::Client &serviceRegistry,
                                      const char *name, desktop::ChannelHandle &channel,
                                      desktop::SystemCallError &status) {
  auto request = serviceRegistry.openRequest();
  request.setName(name);

  auto response = co_await request.send();
  status = response.status();

  if (response.ok()) {
    // ok() already means a handle arrived and that it named a channel, so there is nothing left to
    // check about it. It outlives the reply, which is why it is taken out of the response.
    channel = response.handles.service;
  }

  executor.stop();
}

static desktop::SystemCallError openService(const char *name, desktop::ChannelHandle &channel) {
  auto bootstrap = desktop::base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    debugf("This process was created holding no channel, so there is nothing to ask.\n");
    return desktop::SystemCallError::kNotFound;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return desktop::SystemCallError::kNoMemory;
  }

  auto status = desktop::SystemCallError::kSuccess;
  desktop::base::rpc::Client transport(executor, bootstrap,
                                       desktop::rpc::ServiceRegistry::kInterfaceId);
  desktop::rpc::ServiceRegistry::Client serviceRegistry(transport);

  transport.start();
  executor.spawn(openClient(executor, serviceRegistry, name, channel, status));
  executor.run();

  return status;
}

// Asks the Loader to start a program, on the channel this process was created holding.
//
// Everything before this was a call to the kernel. This is a call to another program, over the one
// handle this process began with, and what comes back is a process that neither the kernel nor this
// program built -- it was built by the loader, in user mode, because it was asked to.
//
// Twice, because the second one is what proves the loader gives a finished process back. A session
// is collected at the launch after it ended, so a loader that never reclaimed anything and one that
// does look identical until something is started for a second time.
static desktop::base::Task loaderClient(desktop::base::Executor &executor,
                                        desktop::rpc::Loader::Client &loader, int &failures) {
  // Hello's own choice, which is what makes reading it back evidence that the process that ran was
  // the one asked for rather than something that merely ended.
  constexpr long kHelloExitCode = 7;

  for (int turn = 1; turn <= 2; ++turn) {
    auto request = loader.launchRequest();
    request.setName("Hello");

    if (turn == 2) {
      auto arguments = request.initArguments(3);
      arguments.set(0, "custom-hello");
      arguments.set(1, "one");
      arguments.set(2, "two");
      auto environment = request.initEnvironment(1);
      environment.set(0, "DESKTOP_LOADER_TEST=passed");
    }

    auto response = co_await request.send();
    if (!response.ok()) {
      debugf("  launching Hello failed with %ld.\n", static_cast<long>(response.status()));
      ++failures;
      break;
    }

    // ok() already means a handle arrived and that it named a process, so there is nothing left to
    // check about it. It outlives the reply, which is why it is taken out of the response.
    auto started = response.handles.process;
    debugf("  turn %d: the Loader started Hello, answering with process handle %llu.\n", turn,
           static_cast<unsigned long long>(static_cast<uint64_t>(started)));

    // Waited for here rather than after the executor stops, because a handle to a process is a
    // thing that becomes signalled and this is what waiting on one looks like when there is an
    // executor to wait in.
    if (auto status = co_await desktop::base::Awaitable(executor, started);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  waiting for Hello failed with %ld.\n", static_cast<long>(status));
      ++failures;
      break;
    }

    long code = -1;
    desktop::base::processGetExitCode(started, &code);
    debugf("  turn %d: Hello exited with code %ld, expecting %ld.\n", turn, code, kHelloExitCode);

    if (code != kHelloExitCode) {
      ++failures;
    }

    desktop::base::handleClose(started);
  }

  // A name the archive does not carry. The loader has to answer rather than stop, because a service
  // a caller can end by asking for the wrong thing is not a service.
  auto missing = loader.launchRequest();
  missing.setName("NotInTheArchive");

  auto refused = co_await missing.send();
  debugf("  asking for a program that is not there answered %ld.\n",
         static_cast<long>(refused.status()));

  if (refused.ok()) {
    debugf("  it should not have succeeded.\n");
    ++failures;
  }

  // A bare name is an application of the archive and a path is somewhere in the namespace, which is
  // what a program off a volume is asked for by -- useNamespace does that one, where the namespace
  // is already assembled. This is the same call reaching nowhere, which still has to be answered.
  auto absolute = loader.launchRequest();
  absolute.setName("/Nowhere/Apps/Hello");

  auto pathRefused = co_await absolute.send();
  debugf("  asking with a path that names nothing answered %ld.\n",
         static_cast<long>(pathRefused.status()));
  if (pathRefused.ok()) {
    debugf("  a path the namespace does not hold should not start anything.\n");
    ++failures;
  }

  executor.stop();
}

// Exercises the loader's own interface: the one thing this process can do that it was given rather
// than born with.
//
// Reached through the service registry now rather than directly. The channel this process was
// created holding is a ServiceRegistry, and the Loader is one of the things findable through it --
// which is what makes it possible for there to be a second service at all.
static int useLoader() {
  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("Opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  debugf("Asking the Loader for another program, on channel %llu:\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(channel)));

  desktop::base::Executor executor;
  if (!executor.valid()) {
    debugf("The loader exercise could not create an executor.\n");
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);

  transport.start();
  executor.spawn(loaderClient(executor, loader, failures));
  executor.run();

  debugf("  closing the loader channel: %ld.\n",
         static_cast<long>(desktop::base::handleClose(channel)));

  return failures;
}

// A Stream this program serves itself, so that what a launched program prints comes back here
// instead of going to the screen.
//
// This is the whole of what redirecting is. There is no mode, no path and nothing the child knows
// about: the Loader put a channel in its table when it built it, the C library found that channel
// in the auxiliary vector, and descriptor one is that channel. What is on the other end happens to
// be this class.
class CapturedStream : public desktop::rpc::Stream::Service {
public:
  desktop::base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    captured_.append(reinterpret_cast<const char *>(data.begin()), data.size());

    context.results().setWritten(data.size());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled readiness(ReadinessContext context) override {
    context.results().setReadable(true);
    context.results().setWritable(true);
    context.reply();
    co_return;
  }

  const std::string &captured() const { return captured_; }

private:
  std::string captured_;
};

// The other direction: bytes a child reads rather than writes. Once the fixture has been consumed
// this answers with an empty result, which is the stream reaching end of file.
class CannedStream : public desktop::rpc::Stream::Service {
public:
  explicit CannedStream(std::string contents) : contents_(std::move(contents)) {}

  desktop::base::rpc::Handled read(ReadContext context) override {
    auto wanted = static_cast<size_t>(context.params().getCount());
    auto left = contents_.size() - position_;
    auto moved = wanted < left ? wanted : left;
    auto data = context.results().initData(static_cast<unsigned>(moved));
    if (moved) {
      memcpy(data.begin(), contents_.data() + position_, moved);
      position_ += moved;
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled readiness(ReadinessContext context) override {
    context.results().setReadable(true);
    context.results().setWritable(true);
    context.reply();
    co_return;
  }

private:
  std::string contents_;
  size_t position_ = 0;
};

// Launches Hello with a stream of this program's own, waits for it, and reads back what it printed.
static desktop::base::Task redirectedLauncher(desktop::base::Executor &executor,
                                              desktop::rpc::Loader::Client &loader,
                                              desktop::ChannelHandle stream, int &failures) {
  auto request = loader.launchRequest();
  request.setName("Hello");

  // Moved, not shared. The far end of the pair goes into the child's table as the process is made,
  // and this end is the one being served above.
  request.handles.standardOut = desktop::base::ChannelRef(stream);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching Hello with a stream of our own failed with %ld.\n",
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};

  // Waiting for it is what makes the capture complete: everything it printed was written before it
  // exited, and a reply this program sent is a write that had already arrived.
  auto ended = co_await desktop::base::Awaitable(executor, child.handle());
  if (ended != desktop::SystemCallError::kSuccess) {
    debugf("  waiting for the redirected Hello failed with %ld.\n", static_cast<long>(ended));
    ++failures;
  }

  executor.stop();
}

// Asking the Loader to end every app, which this program is not allowed to do.
//
// The restriction is the point. Only the program declaring the `power` service may ask, and the
// Loader decides that from the session the connection was opened from rather than from anything in
// the message -- so there is nothing this program could put in one to pass. The permitted path is
// exercised by the Power service itself; see services/power.md.
static desktop::base::Task endProgramsCaller(desktop::base::Executor &executor,
                                             desktop::rpc::Loader::Client &loader, int &failures) {
  auto request = loader.endProgramsRequest();
  request.setScope(::ProgramScope::APPS);
  request.setGraceMilliseconds(0);

  auto answer = co_await request.send();
  debugf("  asking to end every app: %ld.\n",
         static_cast<long>(answer.ok() ? desktop::SystemCallError::kSuccess : answer.status()));

  if (answer.ok() || (answer.status() != desktop::SystemCallError::kAccess)) {
    debugf("  a program that is not the power service was not refused.\n");
    ++failures;
  }

  executor.stop();
}

static int refusesToEndPrograms() {
  debugf("Asking the Loader to stop every program:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  executor.spawn(endProgramsCaller(executor, loader, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

// Exercises redirection: a program's output going where its parent said rather than to the console.
static int useRedirection() {
  debugf("Launching Hello with its output pointed back at this program:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  auto pair = desktop::base::Channel::create();

  CapturedStream captured;
  desktop::rpc::Stream::Server server(executor, pair.first.handle(), captured);
  server.start();

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  executor.spawn(redirectedLauncher(executor, loader, pair.second.release(), failures));
  executor.run();

  desktop::base::handleClose(channel);

  // What it printed, which went nowhere near the screen. Hello says three things and names itself
  // in the first of them, which is what makes this the child's output rather than anybody else's.
  const auto &text = captured.captured();
  debugf("  captured %llu bytes of its output.\n", static_cast<unsigned long long>(text.size()));

  if (text.find("Hello from Hello") == std::string::npos) {
    debugf("  the capture does not hold what Hello prints, so its output went elsewhere.\n");
    ++failures;
  }

  if (text.find("Exiting with 7.") == std::string::npos) {
    debugf("  the capture stops before Hello's last line.\n");
    ++failures;
  }

  // Printed back out, which goes to the console: this program was given no stream, so the two ends
  // of the exercise are visibly different places.
  size_t start = 0;
  while (start < text.size()) {
    auto end = text.find('\n', start);
    end = (end == std::string::npos) ? text.size() : end;
    debugf("    | %.*s\n", static_cast<int>(end - start), text.data() + start);
    start = end + 1;
  }

  return failures;
}

// Both ends of the child's streams, closed from a task of their own rather than from inside the
// handler that asks for it: the read that asks is still being unwound there.
struct StreamHangup {
  desktop::rpc::Stream::Server *input = nullptr;
  desktop::rpc::Stream::Server *output = nullptr;
  desktop::base::Channel *inputChannel = nullptr;
  desktop::base::Channel *outputChannel = nullptr;
};

static desktop::base::Task hangUpStreams(StreamHangup &ends) {
  ends.input->stop();
  ends.output->stop();
  ends.inputChannel->close();
  ends.outputChannel->close();
  co_return;
}

// What a program sees when the far end of its streams goes: a console window somebody closed.
//
// Reads are kept rather than answered, so the child is waiting on one when the hangup happens.
// That first read is what triggers it: the parent has no other way of knowing the child has got
// that far, and a pause in place of that signal would make this a race.
class HangingStream : public desktop::rpc::Stream::Service {
public:
  HangingStream(desktop::base::Executor &executor, StreamHangup &ends)
      : executor_(executor), ends_(ends) {}

  desktop::base::rpc::Handled read(ReadContext context) override {
    // The context owns the call's reply target, so keeping it is keeping the read pending.
    held_.push_back(std::move(context));
    if (held_.size() == 1) {
      executor_.spawn(hangUpStreams(ends_));
    }
    co_return;
  }

  desktop::base::rpc::Handled write(WriteContext context) override {
    context.results().setWritten(context.params().getData().size());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled readiness(ReadinessContext context) override {
    context.results().setReadable(false);
    context.results().setWritable(true);
    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  StreamHangup &ends_;
  std::vector<ReadContext> held_;
};

// The child of the hangup test. Everything it checks happens after its streams have gone, so it
// cannot say anything through them: failures go to the log, which is a channel of its own and
// still there, and the count comes back as the exit status.
static int hungUpStreamsChild() {
  int failures = 0;

  // Waiting here when the far end closes, which is the case that matters most: a read already
  // pending when a console window is closed. No bytes and no error is the end of the input.
  char byte = 0;
  auto pending = read(STDIN_FILENO, &byte, 1);
  if (pending != 0) {
    desktop::base::logError("A read pending when the stream went answered %ld, errno %d.",
                            static_cast<long>(pending), errno);
    ++failures;
  }

  // The other half: a read begun after the far end has gone rather than one that was already
  // waiting. The two fail differently underneath and have to answer the same.
  auto again = read(STDIN_FILENO, &byte, 1);
  if (again != 0) {
    desktop::base::logError("A read of a stream that had gone answered %ld, errno %d.",
                            static_cast<long>(again), errno);
    ++failures;
  }

  // Ready rather than an error, so that a program polling around a delay is not left with no
  // delay to wait out.
  pollfd waiting = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
  auto ready = poll(&waiting, 1, 0);
  if ((ready != 1) || !(waiting.revents & POLLIN)) {
    desktop::base::logError("Polling a stream that had gone answered %d with revents %d, errno %d.",
                            ready, waiting.revents, errno);
    ++failures;
  }

  // And the writer is told, rather than having its bytes diverted to the debug port for as long as
  // it runs.
  auto written = write(STDOUT_FILENO, "gone", 4);
  if ((written != -1) || (errno != EIO)) {
    desktop::base::logError("Writing to a stream that had gone answered %ld, errno %d.",
                            static_cast<long>(written), errno);
    ++failures;
  }

  return failures;
}

static desktop::base::Task hungUpStreamsLauncher(desktop::base::Executor &executor,
                                                 desktop::rpc::Loader::Client &loader,
                                                 desktop::ChannelHandle input,
                                                 desktop::ChannelHandle output, int &failures) {
  auto request = loader.launchRequest();
  request.setName("TestSuite");
  auto arguments = request.initArguments(2);
  arguments.set(0, "TestSuite");
  arguments.set(1, "--hung-up-streams");
  request.handles.standardIn = desktop::base::ChannelRef(input);
  request.handles.standardOut = desktop::base::ChannelRef(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    desktop::base::logError("Launching the hangup child failed with %ld.",
                            static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};
  if (auto status = co_await desktop::base::Awaitable(executor, child.handle());
      status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Waiting for the hangup child failed with %ld.",
                            static_cast<long>(status));
    ++failures;
    executor.stop();
    co_return;
  }

  long code = -1;
  child.tryExitCode(&code);
  if (code) {
    desktop::base::logError("The hangup child failed %ld of its check(s).", code);
    failures += (code > 0) ? static_cast<int>(code) : 1;
  }

  executor.stop();
}

// A program whose terminal goes while it is using it, which is what closing a console window does
// to everything still connected to that Console. See services/output.md.
static int useStreamHangup() {
  debugf("Taking a child's streams away while it is using them:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  auto input = desktop::base::Channel::create();
  auto output = desktop::base::Channel::create();

  StreamHangup ends;
  HangingStream serving(executor, ends);
  desktop::rpc::Stream::Server inputServer(executor, input.first.handle(), serving);
  desktop::rpc::Stream::Server outputServer(executor, output.first.handle(), serving);
  ends.input = &inputServer;
  ends.output = &outputServer;
  ends.inputChannel = &input.first;
  ends.outputChannel = &output.first;
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  executor.spawn(hungUpStreamsLauncher(executor, loader, input.second.release(),
                                       output.second.release(), failures));
  executor.run();

  transport.stop();
  desktop::base::handleClose(channel);
  return failures;
}

// Runs the minimal zsh port as a real child, including one command that becomes a second child.
// This is intentionally a language-level check rather than a version check: it proves that the
// shell can parse and execute useful input with the process and file surfaces DesktopOS provides.
static desktop::base::Task zshLauncher(desktop::base::Executor &executor,
                                       desktop::rpc::Loader::Client &loader,
                                       desktop::ChannelHandle input, desktop::ChannelHandle output,
                                       int &failures) {
  auto request = loader.launchRequest();
  request.setName("zsh");

  auto arguments = request.initArguments(4);
  arguments.set(0, "zsh");
  arguments.set(1, "-f");
  arguments.set(2, "-c");
  arguments.set(
      3, // Where the shell thinks it started, before anything moves it. zsh works this
         // out by comparing stat(".") against stat($HOME) and then against stat($PWD), so
         // it is really a check that two different directories have two different inode
         // numbers -- with st_ino zero everywhere it accepted $HOME and believed it was
         // in "/" whatever the environment said.
      "print -- start:$PWD; "
      "print -- builtin:$DESKTOP_ZSH_TEST; "
      "shell_function() { print -- function:$1; }; shell_function works; "
      "cd /Desktop/Apps || exit 10; print -- cwd:$PWD; "
      "print -- /Desktop/Apps/H*; "
      "Hello; print -- external:$?; "
      // Checks shell path handling: relative paths use inherited PWD, and PATH lookup
      // finds the installed Toybox applet symlinks.
      "cd /Desktop/Settings/System || exit 11; wc -c Log.json; "
      "basename /one/two/three; "
      // Every pipeline stage is an independently launched program. Absolute names are
      // intentional where zsh has a builtin of the same name: a builtin cannot run in
      // the shell and the Stream relay concurrently without cloning the shell.
      "/Desktop/Apps/printf 'alpha\\nbeta\\n' | "
      "  /Desktop/Apps/sed 's/^/pipeline-basic:/'; "
      "/Desktop/Apps/cat | /Desktop/Apps/sed 's/^/pipeline-input:/'; "
      "/Desktop/Apps/printf 'three\\n' | /Desktop/Apps/tr a-z A-Z | "
      "  /Desktop/Apps/sed 's/^/pipeline-three:/'; "
      "value=expanded; /Desktop/Apps/printf 'pipeline-arg:%s\\n' \"$value\" | "
      "  /Desktop/Apps/cat; "
      "/Desktop/Apps/printf '%s\\n' /Desktop/Apps/H* | "
      "  /Desktop/Apps/sed 's#^#pipeline-glob:#'; "
      // More than the relay's 64 KiB capacity, proving that a writer and reader make
      // progress together instead of the shell buffering an entire command's output.
      "/Desktop/Apps/seq 1 20000 | /Desktop/Apps/wc -l | "
      "  /Desktop/Apps/sed 's/^/pipeline-large:/'; "
      // head closes its input while yes is still writing. The runner ends the producer
      // with the conventional SIGPIPE-shaped status even though the OS has no signals.
      "/Desktop/Apps/yes early | /Desktop/Apps/head -n 1 | "
      "  /Desktop/Apps/sed 's/^/pipeline-early:/'; "
      "print -- pipeline-early-status:${(j:,:)pipestatus}:$?; "
      // The diagnostic begins on stderr, and |& is what puts it into sed's stdin.
      "/Desktop/Apps/ls /definitely-not-present |& "
      "  /Desktop/Apps/sed 's/^/pipeline-stderr:/'; "
      "/Desktop/Apps/false | /Desktop/Apps/true; "
      "print -- pipeline-status:${(j:,:)pipestatus}:$?; "
      "setopt pipefail; /Desktop/Apps/false | /Desktop/Apps/true; "
      "print -- pipeline-pipefail:${(j:,:)pipestatus}:$?; unsetopt pipefail; "
      "! /Desktop/Apps/true | /Desktop/Apps/false; "
      "print -- pipeline-not:${(j:,:)pipestatus}:$?; "
      // Rejected before wc is launched: only external stages are in the reduced model.
      "print nope | /Desktop/Apps/wc -l; print -- pipeline-rejected:$?; "
      // Collection also resolves every executable before the first stage can start.
      "/Desktop/Apps/not-there | /Desktop/Apps/true; "
      "print -- pipeline-not-found:${(j:,:)pipestatus}:$?; "
      // Redirection. The shell performs these on its own descriptors, upstream's way,
      // and the launcher hands a child whatever descriptors 0, 1 and 2 have become --
      // so a builtin, a compound command and an external command all redirect through
      // the one mechanism. The directory is made by the test before the shell starts.
      "dir=/Volumes/Data/redirection; "
      "print -- one > $dir/out; print -- two >> $dir/out; "
      // Two reads under one redirection, which is a compound command run in this shell:
      // they share the descriptor, so the second continues where the first stopped.
      "{ read first; read second } < $dir/out; "
      "print -- redir-file:$first:$second; "
      // The line that says fixfds() put descriptor 1 back. Everything after it in this
      // capture is proof of the same thing, but this is the one that names it.
      "print -- redir-restored; "
      "/Desktop/Apps/sed 's/^/redir-in:/' < $dir/out; "
      "/Desktop/Apps/printf 'copied\\n' > $dir/copied; "
      "read copied < $dir/copied; print -- redir-copied:$copied; "
      "/Desktop/Apps/ls /definitely-not-present 2> $dir/errors; "
      "print -- redir-status:$?; "
      "read failure < $dir/errors; print -- redir-stderr:${failure:+seen}; "
      "/Desktop/Apps/ls /definitely-not-present > $dir/merged 2>&1; "
      "read merged < $dir/merged; print -- redir-merged:${merged:+seen}; "
      // Both ends of one child, neither of them this shell's.
      "/Desktop/Apps/cat < $dir/out > $dir/session; "
      "{ read through } < $dir/session; print -- redir-through:$through; "
      // A closed descriptor. The child is given a stream that discards rather than one
      // whose writes fail, which is not what POSIX says -- see ports/zsh/README.md.
      "/Desktop/Apps/printf 'discarded\\n' >&-; print -- redir-closed:$?; "
      // MULTIOS is off, so the last redirection wins rather than a tee being forked.
      "print -- last > $dir/out > $dir/appended; "
      "read multios < $dir/appended; print -- redir-multios:$multios; "
      // Still rejected, and rejected before anything is opened: process substitution
      // is a second process joined by a pipe, and a subshell is a clone of this one.
      // Under eval, because the diagnostic is an error and an error ends a -c script --
      // eval is what puts the shell back on its feet so the rest of this can run.
      "eval '/Desktop/Apps/cat < <(/Desktop/Apps/true)'; "
      "print -- redir-substitution:$?; "
      "eval '( print -- sub ) > $dir/out'; print -- redir-subshell:$?; "
      // A here-string and a here-document, which are one path in zsh and are bytes in a
      // descriptor of their own here rather than a temporary file somewhere.
      "read here <<< 'string'; print -- redir-herestring:$here; "
      "/Desktop/Apps/sed 's/^/redir-heredoc:/' <<EOF\n"
      "first\n"
      "second\n"
      "EOF\n"
      "{ read one; read two } <<EOF\n"
      "alpha\n"
      "beta\n"
      "EOF\n"
      "print -- redir-heredoc-read:$one:$two; "
      "/Desktop/Apps/cat <<EOF > $dir/here\n"
      "written\n"
      "EOF\n"
      "read stored < $dir/here; print -- redir-heredoc-file:$stored; "
      // exec, which redirects this shell rather than one command and is not put back
      // afterwards. So the way back is the one every shell uses: keep a copy of the
      // descriptor first. A child launched in between is given the file, because the
      // launcher asks what descriptor 1 is rather than what it was.
      "exec 3>&1; exec > $dir/session; "
      "print -- session-builtin; /Desktop/Apps/printf 'session-child\\n'; "
      "exec 1>&3 3>&-; "
      "{ read builtinLine; read childLine } < $dir/session; "
      "print -- redir-exec:$builtinLine:$childLine; "
      // This shell's output is a capture rather than a screen, and says so. A file says so too,
      // which is the same question asked of a descriptor that was redirected.
      "[[ -t 1 ]] && print -- tty-shell:yes || print -- tty-shell:no; "
      "{ [[ -t 1 ]] && print -- yes || print -- no } > $dir/out; "
      "read watched < $dir/out; print -- tty-file:$watched; "
      "/Desktop/Apps/tty | /Desktop/Apps/sed 's/^/tty-piped:/'; "
      // A pipeline stage's own redirections, which the collector opens before any stage
      // is launched: the shell has not become any of these processes and so cannot use
      // its own descriptors for them.
      "print -- gamma > $dir/out; print -- delta >> $dir/out; "
      "/Desktop/Apps/cat < $dir/out | /Desktop/Apps/sed 's/^/stage-in:/'; "
      "/Desktop/Apps/printf 'piped\\n' | /Desktop/Apps/tr a-z A-Z > $dir/copied; "
      "read piped < $dir/copied; print -- stage-out:$piped; "
      "/Desktop/Apps/sed 's/^/stage-here:/' <<EOF | /Desktop/Apps/cat\n"
      "document\n"
      "EOF\n"
      "/Desktop/Apps/ls /definitely-not-present 2> $dir/errors | /Desktop/Apps/cat; "
      "read staged < $dir/errors; print -- stage-error:${staged:+seen}; "
      "/Desktop/Apps/ls /definitely-not-present |& /Desktop/Apps/sed 's/^/stage-merged:/' "
      "  > $dir/merged; "
      "read staged < $dir/merged; print -- stage-merged-file:${staged:+seen}; "
      // Refused: the pipe owns the end a middle stage would be redirecting, and nothing
      // is opened or launched for a pipeline that says otherwise.
      "/Desktop/Apps/cat > $dir/session | /Desktop/Apps/wc -l; "
      "print -- stage-rejected:$?; "
      "print -- redir-last");

  auto environment = request.initEnvironment(5);
  environment.set(0, "PATH=/Desktop/Apps");
  // A HOME that is deliberately not where the shell starts, which is what makes the check above
  // mean something: zsh prefers $HOME when it cannot tell the two apart.
  environment.set(1, "HOME=/");
  environment.set(2, "TERM=dumb");
  environment.set(3, "DESKTOP_ZSH_TEST=passed");
  environment.set(4, "PWD=/Desktop");
  request.handles.standardIn = desktop::base::ChannelRef(input);
  request.handles.standardOut = desktop::base::ChannelRef(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching zsh failed with %ld.\n", static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};
  if (co_await desktop::base::Awaitable(executor, child.handle()) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  waiting for zsh failed.\n");
    ++failures;
  } else {
    long code = -1;
    desktop::base::processGetExitCode(child.handle(), &code);
    if (code) {
      debugf("  zsh exited with %ld.\n", code);
      ++failures;
    }
  }

  executor.stop();
}

// Where the redirection cases in the script below write. Made here rather than by the shell so
// that what is being tested is redirection and not whichever toybox command would have made it,
// and cleaned first because the volume is not remade between boots.
constexpr const char *kRedirectionDirectory = "/Volumes/Data/redirection";

static void clearRedirectionDirectory() {
  for (const char *name : {"out", "appended", "errors", "merged", "copied", "session", "here"}) {
    unlink((std::string(kRedirectionDirectory) + "/" + name).c_str());
  }
  rmdir(kRedirectionDirectory);
}

static int useZsh() {
  debugf("Running a foreground zsh command script through the Loader:\n");

  clearRedirectionDirectory();
  if (mkdir(kRedirectionDirectory, 0755)) {
    debugf("  making somewhere for the shell to redirect into said errno %d.\n", errno);
    return 1;
  }

  desktop::ChannelHandle channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  auto input = desktop::base::Channel::create();
  auto output = desktop::base::Channel::create();
  CannedStream canned("inherited\n");
  CapturedStream captured;
  desktop::rpc::Stream::Server inputServer(executor, input.first.handle(), canned);
  desktop::rpc::Stream::Server outputServer(executor, output.first.handle(), captured);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(
      zshLauncher(executor, loader, input.second.release(), output.second.release(), failures));
  executor.run();
  desktop::base::handleClose(channel);

  const auto &text = captured.captured();
  const char *expected[] = {
      "start:/Desktop",
      "builtin:passed",
      "function:works",
      "cwd:/Desktop/Apps",
      "/Desktop/Apps/Hello",
      "Hello from Hello",
      "external:7",
      // The relative name a child could only have resolved from an inherited directory, printed
      // by a command the shell found on PATH under its own name.
      "Log.json",
      "three",
      "pipeline-basic:alpha",
      "pipeline-basic:beta",
      "pipeline-input:inherited",
      "pipeline-three:THREE",
      "pipeline-arg:expanded",
      "pipeline-glob:/Desktop/Apps/Hello",
      "pipeline-large:20000",
      "pipeline-early:early",
      "pipeline-early-status:141,0,0:0",
      "pipeline-stderr:",
      "pipeline-status:1,0:0",
      "pipeline-pipefail:1,0:1",
      "pipeline-not:0,1:0",
      "pipeline-rejected:1",
      "pipeline-not-found:127,127:127",
      // Redirection: what was written, and that the shell still had its own output afterwards.
      "redir-file:one:two",
      "redir-restored",
      "redir-in:one",
      "redir-in:two",
      "redir-copied:copied",
      "redir-status:1",
      "redir-stderr:seen",
      "redir-merged:seen",
      "redir-through:one",
      "redir-closed:0",
      "redir-multios:last",
      "redir-substitution:1",
      "redir-subshell:1",
      "redir-herestring:string",
      "redir-heredoc:first",
      "redir-heredoc:second",
      "redir-heredoc-read:alpha:beta",
      "redir-heredoc-file:written",
      "redir-exec:session-builtin:session-child",
      "tty-shell:no",
      "tty-file:no",
      "tty-piped:not a tty",
      "stage-in:gamma",
      "stage-in:delta",
      "stage-out:PIPED",
      "stage-here:document",
      "stage-error:seen",
      "stage-merged-file:seen",
      "stage-rejected:1",
      "redir-last",
  };
  for (auto fragment : expected) {
    if (text.find(fragment) == std::string::npos) {
      debugf("  zsh output did not contain %s.\n", fragment);
      ++failures;
    }
  }

  if (failures) {
    size_t start = 0;
    while (start < text.size()) {
      auto end = text.find('\n', start);
      end = (end == std::string::npos) ? text.size() : end;
      desktop::base::logError("zsh output: %.*s", static_cast<int>(end - start),
                              text.data() + start);
      start = end + 1;
    }
  }

  debugf("  captured %llu bytes from zsh and its child.\n",
         static_cast<unsigned long long>(text.size()));
  return failures;
}

// A terminal of this program's own: it answers what the console answers, hands a child the bytes
// somebody would have typed at it, and keeps what the child drew. That is what makes the line
// editor checkable here rather than only by somebody at a keyboard.
class TerminalStream : public desktop::rpc::Stream::Service {
  struct ForegroundConnection {
    desktop::base::Channel channel;
    std::unique_ptr<desktop::base::rpc::Client> transport;
    std::unique_ptr<desktop::rpc::TerminalForeground::Client> client;
  };

public:
  TerminalStream(desktop::base::Executor &executor, std::string typed,
                 std::vector<unsigned> interruptClaims = {})
      : executor_(executor), typed_(std::move(typed)),
        interruptClaims_(std::move(interruptClaims)) {}

  desktop::base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    captured_.append(reinterpret_cast<const char *>(data.begin()), data.size());
    context.results().setWritten(data.size());
    context.reply();
    co_return;
  }

  // Once the script is used up this still answers empty as a safety net, but the test requires the
  // final raw Ctrl-D to make zsh exit before it asks for that fallback.
  desktop::base::rpc::Handled read(ReadContext context) override {
    auto wanted = static_cast<size_t>(context.params().getCount());

    // The real console recognizes ISIG Ctrl-C before it becomes a byte. Script the same terminal
    // event here so the end-to-end test reaches the descriptor table and zsh's own handler.
    if (wanted && (position_ < typed_.size()) && (typed_[position_] == '\3')) {
      ++position_;
      context.results().initData(0);
      context.results().setEvent(::ReadEvent::INTERRUPT);
      context.reply();
      co_return;
    }

    auto left = typed_.size() - position_;
    auto moved = wanted < left ? wanted : left;
    auto data = context.results().initData(static_cast<unsigned>(moved));
    if (moved) {
      memcpy(data.begin(), typed_.data() + position_, moved);
      position_ += moved;
    } else if (wanted) {
      ++emptyReads_;
    }
    context.results().setEvent(::ReadEvent::NONE);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled mode(ModeContext context) override {
    context.results().setTerminal(true);
    auto reported = context.results().initMode();
    reported.setCanonical(canonical_);
    reported.setEcho(echo_);
    reported.setSignals(true);
    reported.setMinimum(1);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setMode(SetModeContext context) override {
    auto wanted = context.params().getMode();
    canonical_ = wanted.getCanonical();
    echo_ = wanted.getEcho();
    if (!canonical_ && !echo_) {
      ++edits_;
    }
    context.results().setAccepted(true);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled windowSize(WindowSizeContext context) override {
    context.results().setColumns(80);
    context.results().setRows(24);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled readiness(ReadinessContext context) override {
    context.results().setReadable(position_ < typed_.size());
    context.results().setWritable(true);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled claimForeground(ClaimForegroundContext context) override {
    clearForeground();
    desktop::base::Channel channel{desktop::base::ChannelRef(context.paramHandles.controller)};
    if (!channel.valid()) {
      context.results().setAccepted(false);
      context.reply();
      co_return;
    }

    foreground_ = std::make_unique<ForegroundConnection>();
    foreground_->channel = std::move(channel);
    foreground_->transport = std::make_unique<desktop::base::rpc::Client>(
        executor_, foreground_->channel.handle(), desktop::rpc::TerminalForeground::kInterfaceId);
    foreground_->client =
        std::make_unique<desktop::rpc::TerminalForeground::Client>(*foreground_->transport);
    foreground_->transport->start();

    auto claim = ++foregroundClaims_;
    auto generation = ++foregroundGeneration_;
    if (std::find(interruptClaims_.begin(), interruptClaims_.end(), claim) !=
        interruptClaims_.end()) {
      executor_.spawn(interruptAfterDelay(generation));
    }

    context.results().setAccepted(true);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled releaseForeground(ReleaseForegroundContext context) override {
    auto accepted = foreground_ != nullptr;
    clearForeground();
    context.results().setAccepted(accepted);
    context.reply();
    co_return;
  }

  const std::string &captured() const { return captured_; }

  // How many times something asked to read a key at a time and draw its own line, which is the
  // whole of what a line editor needs a terminal for. Once per line it edits, so more than one
  // means it went on editing after whatever happened in between.
  unsigned edits() const { return edits_; }
  unsigned emptyReads() const { return emptyReads_; }
  unsigned foregroundClaims() const { return foregroundClaims_; }
  unsigned interruptReplies() const { return interruptReplies_; }

private:
  desktop::base::Task interruptAfterDelay(unsigned generation) {
    auto timer = desktop::base::Timer::create();
    timer.set(desktop::kSystemCallTimerRelative, 50000);
    (void)co_await desktop::base::Awaitable(executor_, timer.handle());
    if ((generation != foregroundGeneration_) || !foreground_) {
      co_return;
    }

    auto answered = co_await foreground_->client->interruptRequest().send();
    if (answered.ok()) {
      ++interruptReplies_;
    }
  }

  void clearForeground() {
    ++foregroundGeneration_;
    if (foreground_) {
      foreground_->transport->stop();
      foreground_->channel.close();
      retiredForegrounds_.push_back(std::move(foreground_));
    }
    std::erase_if(retiredForegrounds_,
                  [](const auto &connection) { return connection->transport->finished(); });
  }

  desktop::base::Executor &executor_;
  std::string typed_;
  std::string captured_;
  size_t position_ = 0;
  bool canonical_ = true;
  bool echo_ = true;
  unsigned edits_ = 0;
  unsigned emptyReads_ = 0;
  std::vector<unsigned> interruptClaims_;
  std::unique_ptr<ForegroundConnection> foreground_;
  std::vector<std::unique_ptr<ForegroundConnection>> retiredForegrounds_;
  unsigned foregroundGeneration_ = 0;
  unsigned foregroundClaims_ = 0;
  unsigned interruptReplies_ = 0;
};

// Starts an interactive shell on that terminal. No -c and no script: what makes this shell read a
// line is that its input says it is a terminal, which is the same thing that makes it use ZLE.
static desktop::base::Task zleLauncher(desktop::base::Executor &executor,
                                       desktop::rpc::Loader::Client &loader,
                                       desktop::ChannelHandle input, desktop::ChannelHandle output,
                                       int &failures) {
  auto request = loader.launchRequest();
  request.setName("zsh");

  auto arguments = request.initArguments(1);
  arguments.set(0, "zsh");

  auto environment = request.initEnvironment(5);
  environment.set(0, "PATH=/Desktop/Apps");
  environment.set(1, "HOME=/");
  environment.set(2, "TERM=xterm-256color");
  environment.set(3, "PWD=/Desktop");
  environment.set(4, "COLORTERM=truecolor");

  request.handles.standardIn = desktop::base::ChannelRef(input);
  request.handles.standardOut = desktop::base::ChannelRef(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching an interactive zsh failed with %ld.\n",
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};
  if (co_await desktop::base::Awaitable(executor, child.handle()) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  waiting for the interactive zsh failed.\n");
    ++failures;
  }

  executor.stop();
}

// The line editor, end to end: completion, a command, an up arrow, and a return.
static int useZle() {
  debugf("Running zsh's line editor against a terminal of this program's own:\n");

  desktop::ChannelHandle channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;

  // The arithmetic is what makes the check mean something: what is typed says 6*7 and what comes
  // back says 42, so a 42 in the capture is a command that ran rather than a line that echoed.
  //
  // The external command in front of it is the point of the first line rather than scenery. Running
  // one takes the path that upstream only reaches after forking, and everything on that path is
  // written for a process that is about to become the command -- including turning the line editor
  // off. Nothing here forks, so a shell that runs `true` and then still edits is a shell that did
  // not do that to itself.
  TerminalStream terminal(executor,
                          "print -P '%F{red}basic%f %F{196}indexed%f %F{#123456}rgb%f'\r"
                          // The first TAB loads zsh/compctl and completes a builtin command name.
                          // No space follows it: an accepted command completion supplies its own.
                          "ec\tcompletion-command\r"
                          // A command argument takes the default file-completion path. basename
                          // makes what ran distinct from the completed path ZLE drew on the line.
                          "basename /Desktop/Test/Rel\t\r"
                          "/Desktop/Apps/true\r"
                          "/Desktop/Apps/sleep 100\recho foreground:$?\r"
                          "/Desktop/Apps/sleep 100 | /Desktop/Apps/sleep 100\r"
                          "echo pipeline:${(j:,:)pipestatus}:$?\r"
                          "/Desktop/Apps/sleep 100 < /Desktop/Test/Relative.txt\r"
                          "echo redirected:$?\r"
                          "echo $((6*7))\r\33[A\r"
                          // Ctrl-C is a terminal read event, not a byte. It abandons this line and
                          // the command after it proves the editor remains usable.
                          "echo should-not-run\3echo after-interrupt\r"
                          // On a nonempty line Ctrl-D remains ZLE's delete-char-or-list widget.
                          "echo xy\33[D\4\r"
                          // On an empty line the same raw byte tells ZLE to exit.
                          "\4",
                          {3, 4, 5});

  // Two channels and one terminal behind them, because a process is given a stream per descriptor
  // and this is one screen and one keyboard -- which is exactly what the console is.
  auto in = desktop::base::Channel::create();
  auto out = desktop::base::Channel::create();
  desktop::rpc::Stream::Server reading(executor, in.first.handle(), terminal);
  desktop::rpc::Stream::Server writing(executor, out.first.handle(), terminal);
  reading.start();
  writing.start();

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(
      zleLauncher(executor, loader, in.second.release(), out.second.release(), failures));
  executor.run();
  desktop::base::handleClose(channel);

  const auto &text = terminal.captured();
  if (!terminal.edits()) {
    debugf("  nothing asked the terminal for a key at a time, so no editor ran.\n");
    ++failures;
  } else if (terminal.edits() < 3) {
    debugf("  the editor asked for the terminal %u time(s), so it stopped editing after a"
           " command ran.\n",
           terminal.edits());
    ++failures;
  }

  if (terminal.emptyReads()) {
    debugf("  zsh reached backing-stream EOF instead of exiting on Ctrl-D.\n");
    ++failures;
  }
  if ((terminal.foregroundClaims() != 5) || (terminal.interruptReplies() != 3)) {
    debugf("  foreground control made %u claim(s) and answered %u interrupt(s).\n",
           terminal.foregroundClaims(), terminal.interruptReplies());
    ++failures;
  }

  size_t ran = 0;
  for (size_t at = text.find("42"); at != std::string::npos; at = text.find("42", at + 1)) {
    ++ran;
  }

  // Twice: once as typed, and once as the up arrow brought it back.
  if (ran != 2) {
    debugf("  the command ran %llu time(s) instead of twice.\n",
           static_cast<unsigned long long>(ran));
    ++failures;
  }

  // A completed line is also present in ZLE's redraw stream. Require the transformed command
  // output to occupy a line of its own, which proves the completion was accepted and executed.
  auto hasOutputLine = [&text](std::string_view line) {
    for (size_t at = text.find(line); at != std::string::npos; at = text.find(line, at + 1)) {
      auto end = at + line.size();
      if (at && text[at - 1] == '\n' && end < text.size() &&
          (text[end] == '\r' || text[end] == '\n')) {
        return true;
      }
    }
    return false;
  };

  if (!hasOutputLine("completion-command")) {
    debugf("  TAB did not complete and execute the echo builtin.\n");
    ++failures;
  }
  if (!hasOutputLine("Relative.txt")) {
    debugf("  TAB did not complete /Desktop/Test/Relative.txt.\n");
    ++failures;
  }
  if (!hasOutputLine("foreground:130")) {
    debugf("  Ctrl-C did not terminate a foreground command with status 130.\n");
    ++failures;
  }
  if (!hasOutputLine("pipeline:130,130:130")) {
    debugf("  Ctrl-C did not terminate every foreground pipeline stage with status 130.\n");
    ++failures;
  }
  if (!hasOutputLine("redirected:130")) {
    debugf("  redirected stdin disconnected foreground control from SHTTY.\n");
    ++failures;
  }
  if (hasOutputLine("should-not-run") || !hasOutputLine("after-interrupt")) {
    debugf("  Ctrl-C did not discard one line and leave the next prompt usable.\n");
    ++failures;
  }
  if (!hasOutputLine("x")) {
    debugf("  Ctrl-D did not retain ZLE's nonempty-line delete behavior.\n");
    ++failures;
  }

  // TERM=xterm-256color reports 256 colors and zsh also knows its conventional true-color form.
  // These are the exact sequences the console parser consumes, checked here before a screen removes
  // them.
  if ((text.find("\33[38;5;1mbasic") == std::string::npos) ||
      (text.find("\33[38;5;196mindexed") == std::string::npos) ||
      (text.find("\33[38;2;18;52;86mrgb") == std::string::npos)) {
    debugf("  zsh did not emit basic, indexed and RGB terminal colors.\n");
    ++failures;
  }

  if (failures) {
    size_t start = 0;
    while (start < text.size()) {
      auto end = text.find('\n', start);
      end = (end == std::string::npos) ? text.size() : end;
      desktop::base::logError("editor output: %.*s", static_cast<int>(end - start),
                              text.data() + start);
      start = end + 1;
    }
  }

  debugf("  captured %llu bytes from the editor.\n", static_cast<unsigned long long>(text.size()));
  return failures;
}

// Runs one toybox command as a child and captures what it printed.
//
// The image is named by argv[0], which is what a shell does and what makes both ways of reaching a
// command the same launch: "toybox" is the multicall binary and the command is argv[1], and every
// other name in /Desktop/Apps is a link to that binary which reads the name back out of argv[0].
static desktop::base::Task
toyboxLauncher(desktop::base::Executor &executor, desktop::rpc::Loader::Client &loader,
               desktop::ChannelHandle output, desktop::ChannelHandle errors,
               const std::vector<std::string> &command, long &code, int &failures) {
  auto request = loader.launchRequest();
  request.setName(command.front().c_str());

  auto arguments = request.initArguments(static_cast<unsigned>(command.size()));
  for (unsigned i = 0; i < arguments.size(); ++i) {
    arguments.set(i, command[i].c_str());
  }

  auto environment = request.initEnvironment(3);
  environment.set(0, "PATH=/Desktop/Apps");
  environment.set(1, "TERM=dumb");
  environment.set(2, "TMPDIR=/Volumes/Data/toys");
  request.handles.standardOut = desktop::base::ChannelRef(output);
  request.handles.standardError = desktop::base::ChannelRef(errors);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching toybox failed with %ld.\n", static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};
  if (co_await desktop::base::Awaitable(executor, child.handle()) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  waiting for toybox failed.\n");
    ++failures;
  } else {
    desktop::base::processGetExitCode(child.handle(), &code);
  }

  executor.stop();
}

// One command, start to finish. A launch of its own per command rather than one shell running
// several, so that what is being tested is toybox and the Loader rather than zsh as well.
static std::string runToybox(const std::vector<std::string> &command, long &code, int &failures) {
  desktop::ChannelHandle channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    ++failures;
    return {};
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    ++failures;
    desktop::base::handleClose(channel);
    return {};
  }

  // A channel each for the two streams, and one capture behind both. A command that fails prints
  // why on stderr, and a capture of stdout alone would show an empty failure.
  //
  // **Two channels and not one handle duplicated.** The descriptor table builds a client per
  // standard stream, each with a transaction space of its own, so two of them on one endpoint hand
  // out colliding identifiers -- and a reply matched by the wrong client leaves the right one
  // waiting for one that will never come. It only shows when a child writes to both.
  auto out = desktop::base::Channel::create();
  auto error = desktop::base::Channel::create();

  CapturedStream captured;
  desktop::rpc::Stream::Server outServer(executor, out.first.handle(), captured);
  desktop::rpc::Stream::Server errorServer(executor, error.first.handle(), captured);
  outServer.start();
  errorServer.start();

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(toyboxLauncher(executor, loader, out.second.release(), error.second.release(),
                                command, code, failures));
  executor.run();
  desktop::base::handleClose(channel);

  return captured.captured();
}

// CPython, run the way anything else in /Desktop/Apps is run.
//
// This is the whole of what the first phase of the port claims: that the interpreter starts,
// evaluates, and exits with the status it was asked for. Starting is the part that is not a
// formality -- Python/bootstrap_hash.c seeds the hash randomisation before anything else runs and
// gives up if it cannot, so a working getentropy over the kernel's generator is what the first of
// these checks really proves. The standard library is not here yet; every module named below is
// either built in or frozen into the binary.
//
// runToybox launches whatever argv[0] names, as the note above useStatsUtilities says, so this
// needs nothing of its own.
static int usePython() {
  int failures = 0;
  long code = 0;

  auto expect = [&](const std::vector<std::string> &command, long wanted,
                    const char *wantedOutput) {
    code = -1;
    auto output = runToybox(command, code, failures);

    // logError rather than debugf, for the reason useZle reports the same way: the logger boots at
    // info and drops debugf, so a failing check here would otherwise say only that it failed. What
    // the interpreter printed is the whole diagnosis when it is a traceback.
    bool wrongCode = (code != wanted);
    bool wrongOutput = wantedOutput && (output.find(wantedOutput) == std::string::npos);
    if (wrongCode) {
      desktop::base::logError("python %s exited %ld, wanted %ld", command[2].c_str(), code, wanted);
      ++failures;
    }

    if (wrongOutput) {
      desktop::base::logError("python %s printed no \"%s\"", command[2].c_str(), wantedOutput);
      ++failures;
    }

    if (wrongCode || wrongOutput) {
      size_t start = 0;
      while (start < output.size()) {
        auto end = output.find('\n', start);
        end = (end == std::string::npos) ? output.size() : end;
        desktop::base::logError("  python said: %.*s", static_cast<int>(end - start),
                                output.data() + start);
        start = end + 1;
      }
    }

    return output;
  };

  // It starts, and arithmetic is the compiler, the evaluator and the object model in one line.
  expect({"python", "-c", "print(1 + 1)"}, 0, "2");

  // An exit status a caller can read, which is what makes the interpreter usable from a shell.
  expect({"python", "-c", "raise SystemExit(3)"}, 3, nullptr);

  // A traceback rather than a silent death, on the stream a traceback belongs on.
  expect({"python", "-c", "raise ValueError('deliberate')"}, 1, "ValueError: deliberate");

  // The frozen import system, reached through a module that is frozen rather than built in. This
  // is Python/frozen_modules and zipimport's half of the loader working with no file system
  // underneath it at all.
  expect({"python", "-c", "import os, posixpath, stat; print(posixpath.join('a', 'b'))"}, 0, "a/b");

  // Built-in extension modules, and the two the system had to supply something real for: time
  // reaches the ClockGet sysdep and os.urandom reaches the kernel's generator.
  expect({"python", "-c", "import time; print(time.time() > 0)"}, 0, "True");
  expect({"python", "-c", "import os; print(len(set(os.urandom(64))) > 1)"}, 0, "True");

  // Threads are real here rather than emulated, so the interpreter that needs them can have them.
  // library/base/mlibc/thread.cpp is what this reaches.
  expect({"python", "-c",
          "import threading; r = []; t = threading.Thread(target=lambda: r.append(7)); t.start();"
          " t.join(); print(r)"},
         0, "[7]");

  // Text, which on this system means the codecs that are compiled in rather than any locale: there
  // is no locale archive in the image, so LC_CTYPE is C whatever the environment says. Written
  // without an escape on either side, because an escape here would be read once by the C compiler
  // and once by Python and the two do not agree about what it means.
  expect({"python", "-c", "print(chr(233).encode('utf-8') == bytes([195, 169]))"}, 0, "True");

  // Reading a file, which is the descriptor table in library/base-cpp/files.cpp reached through
  // _io rather than through the C library's stdio.
  expect({"python", "-c",
          "print(open('/Desktop/Settings/System/Log.json').read().find('level') >= 0)"},
         0, "True");

  // The standard library, out of the zip beside the binary. Everything above this point is either
  // built into the image or frozen into it; everything below is zipimport reading
  // /Desktop/Apps/python314.zip off a sealed volume.
  expect({"python", "-c", "import json; print(json.loads(json.dumps({'a': [1, 2]})))"}, 0,
         "{'a': [1, 2]}");
  expect({"python", "-c", "import re; print(re.findall(r'[0-9]+', 'a12b345'))"}, 0,
         "['12', '345']");
  expect({"python", "-c", "import datetime; print(datetime.date(2026, 9, 8).isoformat())"}, 0,
         "2026-09-08");
  expect({"python", "-c", "import pathlib; print(pathlib.Path('/Desktop/Apps').name)"}, 0, "Apps");
  expect({"python", "-c", "import collections; print(collections.Counter('aab')['a'])"}, 0, "2");
  expect({"python", "-c", "import textwrap; print(textwrap.shorten('a b c d', 5))"}, 0, "[...]");

  // A module whose pure-Python half imports a C accelerator on the way up, so this is both.
  expect({"python", "-c", "import hashlib; print(hashlib.sha256(b'abc').hexdigest()[:8])"}, 0,
         "ba7816bf");

  // Extension modules that are not in the image: files on the volume beside it, found on sys.path
  // and opened by the Loader. json and select above already went through this -- both are among
  // them -- so what these add is saying where a module came from, which is the difference between
  // one that is loaded and one that was linked in.
  expect({"python", "-c",
          "import _json, sys\n"
          "print(_json.__file__.startswith(sys.path[-1]), _json.__file__.endswith('.so'))"},
         0, "True True");
  expect({"python", "-c", "import _io; print(_io.__spec__.origin)"}, 0, "built-in");

  // Which the import system offers at all only because HAVE_DYNAMIC_LOADING is set: without it
  // there is no ExtensionFileLoader and the directory above would hold files nothing looks at.
  expect({"python", "-c", "import _imp; print(_imp.extension_suffixes()[0])"}, 0, ".so");

  // The largest of them, and the one nothing else reaches: tables that were in every image whether
  // or not anything asked for them.
  expect({"python", "-c", "import unicodedata; print(unicodedata.name('A'))"}, 0,
         "LATIN CAPITAL LETTER A");

  // The library reading the file system rather than only itself, which is os.scandir over the
  // dirent d_type that library/base-cpp/files.cpp fills in.
  expect({"python", "-c", "import os; print('python' in os.listdir('/Desktop/Apps'))"}, 0, "True");

  // Writing, which /Desktop is sealed against and /Home is not. meson.build sets HOME to /Home.
  expect({"python", "-c",
          "p = '/Home/python-test.txt'\n"
          "open(p, 'w').write('written')\n"
          "print(open(p).read())\n"
          "import os; os.unlink(p)"},
         0, "written");

  // -m, which is runpy: a frozen module reaching into the zip for the module it was asked to run.
  expect({"python", "-m", "json.tool", "--help"}, 0, "usage");

  // The two sysdeps this port added to the system, checked from the side that wanted them.
  //
  // select() is the Pselect sysdep, written over the same readiness loop poll() uses. Both are
  // asked about a regular file, which is always ready, so what is being checked is the conversion
  // between a bitmap and a list rather than any waiting.
  expect({"python", "-c",
          "import select\n"
          "f = open('/Desktop/Settings/System/Log.json')\n"
          "print(select.select([f], [], [], 0)[0] == [f])"},
         0, "True");
  expect({"python", "-c",
          "import select\n"
          "f = open('/Desktop/Settings/System/Log.json')\n"
          "p = select.poll(); p.register(f.fileno(), select.POLLIN)\n"
          "print(len(p.poll(0)) == 1)"},
         0, "True");

  // sysconf, which without the Sysconf sysdep answered one processor and logged a warning in red
  // for every call. Asked of the kernel rather than written down: meson.build starts QEMU with
  // -smp 4, but smp= on the boot command line is what decides how many of those are started, and a
  // constant here would fail on a machine brought up with fewer.
  desktop::SystemProcessorInfo processors[desktop::kMaxProcessorInfoCount];
  uint64_t processorUptime = 0;
  size_t processorCount = 0;
  if (desktop::base::systemProcessorInfo(processors, desktop::kMaxProcessorInfoCount,
                                         &processorUptime,
                                         &processorCount) == desktop::SystemCallError::kSuccess) {
    auto expected = std::to_string(processorCount);
    expect({"python", "-c", "import os; print(os.cpu_count())"}, 0, expected.c_str());
  }

  // The page size still comes from mlibc's own table rather than from the sysdep, which answers
  // EINVAL for it and lets that table stand. Here to catch the sysdep swallowing a question it
  // was meant to pass on.
  expect({"python", "-c", "import os; print(os.sysconf('SC_PAGESIZE'))"}, 0, "4096");

  // Concurrent file I/O from several threads, which is the question phase 4 turns on: a pipe is
  // one thread writing while another reads, and library/base-cpp/files.cpp holds one executor for
  // every descriptor operation and takes no lock anywhere. CPython releases the GIL around a read,
  // so this is four threads inside that library at once. If the file library is single-threaded by
  // assumption, this is where it says so.
  expect({"python", "-c",
          "import threading\n"
          "seen = []\n"
          "def work():\n"
          "    for _ in range(20):\n"
          "        seen.append(len(open('/Desktop/Settings/System/Log.json').read()))\n"
          "ts = [threading.Thread(target=work) for _ in range(4)]\n"
          "[t.start() for t in ts]\n"
          "[t.join() for t in ts]\n"
          "print(len(seen) == 80 and len(set(seen)) == 1)"},
         0, "True");

  // Pipes: two descriptors over a buffer in this process, which is the first thing here that one
  // thread waits on while another fills it.
  //
  // Round trip inside one thread first, which needs no waiting at all because five bytes fit.
  expect({"python", "-c",
          "import os\n"
          "r, w = os.pipe()\n"
          "os.write(w, b'hello')\n"
          "print(os.read(r, 5))"},
         0, "hello");

  // What it is, which stdio asks of every descriptor it is handed: a fifo, not a terminal, and
  // not seekable.
  expect({"python", "-c",
          "import os, stat\n"
          "r, w = os.pipe()\n"
          "print(stat.S_ISFIFO(os.fstat(r).st_mode), os.isatty(r))"},
         0, "True False");

  // End of file, which is the last writer closing rather than anything the reader is told.
  expect({"python", "-c",
          "import os\n"
          "r, w = os.pipe()\n"
          "os.close(w)\n"
          "print(os.read(r, 16) == b'')"},
         0, "True");

  // A duplicate is another descriptor on the same end, so the pipe is not finished until both of
  // them are closed. This is what the reference counting in files.cpp is for, and getting it wrong
  // reports end of file while somebody can still write.
  expect({"python", "-c",
          "import os\n"
          "r, w = os.pipe()\n"
          "d = os.dup(w)\n"
          "os.close(w)\n"
          "os.write(d, b'still here')\n"
          "print(os.read(r, 32))"},
         0, "still here");

  // More than the buffer holds, across two threads: the writer fills 64 KiB and then waits for the
  // reader to make room. Nothing completes unless the waiting happens with the descriptor table's
  // lock let go, which is the constraint services/files.md records.
  expect({"python", "-c",
          "import os, threading\n"
          "r, w = os.pipe()\n"
          "payload = bytes(range(256)) * 2048\n"
          "def fill():\n"
          "    os.write(w, payload)\n"
          "    os.close(w)\n"
          "t = threading.Thread(target=fill); t.start()\n"
          "got = b''\n"
          "while True:\n"
          "    chunk = os.read(r, 4096)\n"
          "    if not chunk: break\n"
          "    got += chunk\n"
          "t.join()\n"
          "print(got == payload, len(got))"},
         0, "True 524288");

  // Writing with nobody left to read it. POSIX raises SIGPIPE as well; nothing here delivers a
  // signal that a terminal read did not ask for, so the error is the whole of the answer -- which
  // is what a caller that ignores SIGPIPE sees anywhere.
  expect({"python", "-c",
          "import os, errno\n"
          "r, w = os.pipe()\n"
          "os.close(r)\n"
          "try:\n"
          "    os.write(w, b'nobody')\n"
          "    print('no error')\n"
          "except OSError as error:\n"
          "    print(error.errno == errno.EPIPE)"},
         0, "True");

  // Readiness without waiting, which is what makes a pipe pollable: empty is not readable, and
  // written-to is.
  expect({"python", "-c",
          "import os, select\n"
          "r, w = os.pipe()\n"
          "before = select.select([r], [], [], 0)[0]\n"
          "os.write(w, b'x')\n"
          "after = select.select([r], [], [], 0)[0]\n"
          "print(before == [] and after == [r])"},
         0, "True");

  // Starting a child, which is the whole of what ports/python/_posixsubprocess.cpp is for.
  //
  // Lib/subprocess.py is upstream's, unpatched: everything below goes through Popen, which builds
  // the pipes with os.pipe(), starts the child with the one function this port supplies, and
  // collects it with os.waitpid(). toybox is the child because it is already on the volume and
  // says exactly what it was told to.
  expect({"python", "-c",
          "import subprocess\n"
          "r = subprocess.run(['toybox', 'echo', 'from-a-child'], capture_output=True)\n"
          "print(r.returncode, r.stdout.decode().strip())"},
         0, "0 from-a-child");

  // The status a child ended with, which is waitFor turning an exit code into the shape
  // WIFEXITED and WEXITSTATUS read.
  expect({"python", "-c",
          "import subprocess\n"
          "print(subprocess.run(['toybox', 'false']).returncode)"},
         0, "1");

  // Standard error separately from standard output, which is two served streams rather than one
  // and so two threads inside this process.
  expect({"python", "-c",
          "import subprocess\n"
          "r = subprocess.run(['toybox', 'ls', '/Desktop/Nowhere'], capture_output=True)\n"
          "print(r.returncode != 0, b'Nowhere' in r.stderr)"},
         0, "True True");

  // Input as well as output: the parent writes down one pipe while the child's output comes back
  // up another. This is what a single serving thread could not do -- the read of the child's
  // input would have held the thread its output needed.
  expect({"python", "-c",
          "import subprocess\n"
          "r = subprocess.run(['toybox', 'cat'], input=b'through-a-pipe', capture_output=True)\n"
          "print(r.stdout.decode())"},
         0, "through-a-pipe");

  // Something bigger than the pipe holds, so that both sides have to wait for each other.
  expect({"python", "-c",
          "import subprocess\n"
          "payload = b'x' * 300000\n"
          "r = subprocess.run(['toybox', 'cat'], input=payload, capture_output=True)\n"
          "print(r.stdout == payload, len(r.stdout))"},
         0, "True 300000");

  // check_output, which is the shape most callers reach for.
  expect({"python", "-c",
          "import subprocess\n"
          "print(subprocess.check_output(['toybox', 'echo', 'checked']).decode().strip())"},
         0, "checked");

  // A name the Loader cannot resolve. subprocess learns of it through the error pipe the child
  // would have written to, which nothing here execs to close -- so this port writes it instead.
  expect({"python", "-c",
          "import subprocess\n"
          "try:\n"
          "    subprocess.run(['no-such-program-at-all'])\n"
          "    print('no error')\n"
          "except OSError as error:\n"
          "    print('OSError')"},
         0, "OSError");

  // What cannot be done is refused rather than ignored, because a preexec_fn that silently did
  // not run is worse than a child that would not start.
  expect({"python", "-c",
          "import subprocess\n"
          "try:\n"
          "    subprocess.run(['toybox', 'true'], preexec_fn=lambda: None)\n"
          "    print('accepted')\n"
          "except NotImplementedError:\n"
          "    print('refused')"},
         0, "refused");
  return failures;
}

// The statistics utilities, run as a shell would run them.
//
// runToybox launches whatever argv[0] names out of /Desktop/Apps, so it launches these as readily
// as it launches a toybox command. What this proves is the half the host test cannot: that a
// program links, starts, reaches the service and prints something a person asked for. What it
// prints is not compared exactly -- these are figures from a running machine -- so the checks are
// for the parts that do not vary.
static int useStatsUtilities() {
  int failures = 0;
  long code = 0;

  auto contains = [](const std::string &output, const char *what) {
    return output.find(what) != std::string::npos;
  };

  auto expect = [&](const std::vector<std::string> &command, long wanted,
                    std::initializer_list<const char *> parts) {
    code = -1;
    auto output = runToybox(command, code, failures);
    if (code != wanted) {
      debugf("  %s exited %ld, wanted %ld.\n", command.front().c_str(), code, wanted);
      ++failures;
    }

    for (const auto *part : parts) {
      if (!contains(output, part)) {
        debugf("  %s printed no \"%s\": %s\n", command.front().c_str(), part, output.c_str());
        ++failures;
      }
    }

    return output;
  };

  // The command that stops the machine, asked what it does rather than to do it. Running it for
  // real is the end of the run and is asserted from outside; see services/power.md. What this
  // checks is that the program is installed, starts, and reads its arguments -- which is the part
  // a person gets wrong and the part the real ending cannot report.
  expect({"shutdown", "--help"}, 0, {"usage: shutdown", "--reboot", "--halt"});

  expect({"free"}, 0, {"total", "used", "free", "cached", "memory:", "pressure:"});
  expect({"uptime"}, 0, {"up ", "processor", "cpu "});

  // The TestSuite process is running this, so ps has to be able to see it -- and Vfs is running
  // because the program was loaded off a volume.
  expect({"ps"}, 0, {"PID", "PPID", "STATE", "NAME", "TestSuite", "Vfs"});

  // The kernel is left out by default and -a is what shows it.
  auto plain = expect({"ps"}, 0, {});
  auto all = expect({"ps", "-a"}, 0, {"Kernel"});
  failures += contains(plain, "Kernel");
  failures += all.size() <= plain.size();

  // One value, named, and the same value bare. The bare form is what a script reads, so it has to
  // be the number and nothing else.
  auto named = expect({"sysctl", "memory.pagesize"}, 0, {"memory.pagesize = 4096"});
  failures += named != "memory.pagesize = 4096\n";

  auto bare = expect({"sysctl", "-n", "memory.pagesize"}, 0, {});
  failures += bare != "4096\n";

  // A prefix prints its subtree and nothing above it.
  auto subtree = expect({"sysctl", "memory"}, 0, {"memory.total = ", "memory.free = "});
  failures += contains(subtree, "machine.");
  failures += contains(subtree, "process.");

  // And everything, which has to reach all three groups.
  expect({"sysctl"}, 0,
         {"memory.total = ", "machine.uptime = ", "cpu.0.idle = ", "process.0.name = "});

  // A name nothing answers to fails rather than printing nothing and succeeding, which is what a
  // script checking its exit status depends on.
  expect({"sysctl", "nonsense.thing"}, 1, {});

  // The mount table, which is a namespace answer relayed rather than a kernel one.
  expect({"mount"}, 0, {"/Desktop", "type desktopfs", "(ro)"});
  expect({"mount", "-v"}, 0, {"identity ", "read by filesystem.desktopfs"});
  expect({"sysctl", "mount.0.target"}, 0, {"mount.0.target = /"});

  // Devices, and the allocator detail that was previously only ever printed to the debug port.
  expect({"lsdev"}, 0, {"NAME", "CLASS", "DRIVER", "block/0", "driver."});
  // Identifiers every device set has. The PC's hardware set has no virtio device at all.
  expect({"lsdev", "-v"}, 0, {"pci:"});
  expect({"lsdev", "block"}, 0, {"block/0"});

  // A class nothing is bound under fails rather than printing an empty table, which is what a
  // script checking its exit status depends on.
  expect({"lsdev", "nonsense"}, 1, {});

  expect({"sysctl", "allocator"}, 0,
         {"allocator.pagesize = 4096",
          "allocator.region.0.free = ", "allocator.region.0.largest = ", "allocator.pool.free = "});

  // The threads of this very process, which is the one identity the suite can name for certain.
  uint64_t id = 0;
  uint64_t parentId = 0;
  desktop::base::processGetIds(desktop::kCurrentProcess, &id, &parentId);

  auto self = std::to_string(id);
  // "waiting" and not "running": the thread ps asks about is the one blocked on the answer.
  expect({"ps", "-t", self}, 0, {"TID", "STATE", "PAGER", "waiting"});

  // An identity nothing has, and a word that is not one at all.
  expect({"ps", "-t", "999999"}, 1, {});
  expect({"ps", "-t", "notanumber"}, 1, {});

  // top into a pipe is one plain screen: a redraw loop into something that is not a screen would
  // be a file full of escapes. The escape has to be absent, which is the assertion that says so.
  auto screen = expect({"top"}, 0, {"up ", "cpu ", "memory ", "PID", "CPU", "NAME"});
  failures += contains(screen, "\033[");

  expect({"top", "-n", "1"}, 0, {"PID"});

  // Free space, which is the one figure here that is right about a question nobody asked -- see
  // services/storage.md and the note in df itself.
  expect({"df"}, 0, {"MOUNTED ON", "SIZE", "USED", "FREE", "USE%", "/Desktop"});
  expect({"df", "-v"}, 0, {"not bytes you can"});
  expect({"df", "/Desktop"}, 0, {"/Desktop"});
  expect({"df", "/nowhere"}, 1, {});

  return failures;
}

// The Settings command line, run as a shell would run it.
//
// What this proves that the host test cannot is the installed tree: that /Desktop/Settings holds a
// schema per domain, that a fully-qualified key reaches the right one, and that a user write lands
// under /Home/Settings and is read back. See library/settings.md.
static int useSettingsCommand() {
  int failures = 0;
  long code = 0;

  auto contains = [](const std::string &output, const char *what) {
    return output.find(what) != std::string::npos;
  };

  auto expect = [&](const std::vector<std::string> &command, long wanted,
                    std::initializer_list<const char *> parts) {
    code = -1;
    auto output = runToybox(command, code, failures);
    if (code != wanted) {
      desktop::base::logError("  Settings %s exited %ld, wanted %ld: %s", command[1].c_str(), code,
                              wanted, output.c_str());
      ++failures;
    }
    for (const auto *part : parts) {
      if (!contains(output, part)) {
        desktop::base::logError("  Settings %s printed no \"%s\": %s", command[1].c_str(), part,
                                output.c_str());
        ++failures;
      }
    }
    return output;
  };

  // Every installed domain's keys, fully qualified, found by walking the settings tree rather than
  // by naming a file. Interior keys are listed too, which is what system.log.tags is.
  auto keys = expect({"Settings", "list"}, 0, {"system.display.scale"});
  std::vector<std::string> listed;
  for (size_t at = 0, end; (end = keys.find('\n', at)) != std::string::npos; at = end + 1) {
    listed.push_back(keys.substr(at, end - at));
  }
  std::sort(listed.begin(), listed.end());
  const std::vector<std::string> installed = {
      "system.boot.bootVolume",     "system.boot.homeVolume",   "system.boot.initialEnvironment",
      "system.boot.initialProgram", "system.boot.systemVolume", "system.boot.traceCategories",
      "system.display.scale",       "system.log.level",         "system.log.tags",
  };
  if (listed != installed) {
    desktop::base::logError("  Settings list printed other than the installed keys: %s",
                            keys.c_str());
    ++failures;
  }

  // The schema default, which is where the 200% the system ships with comes from.
  auto exact = [&](const std::vector<std::string> &command, const char *wanted) {
    auto output = expect(command, 0, {});
    if (output != wanted) {
      desktop::base::logError("  Settings %s printed \"%s\", wanted \"%s\".", command[1].c_str(),
                              output.c_str(), wanted);
      ++failures;
    }
  };

  exact({"Settings", "get", "system.display.scale"}, "2\n");

  expect({"Settings", "describe", "system.display.scale"}, 0,
         {"Display scaling", "Type: number", "Range: 0.5", "Default: 2", "Current: 2"});

  // The level the build installs, which is info in the test build, and which no file or command
  // may change: the Logger reads it out of the boot archive, where nothing written here reaches.
  exact({"Settings", "get", "system.log.level"}, "info\n");
  expect({"Settings", "describe", "system.log.level"}, 0, {"Read only"});
  expect({"Settings", "set", "system.log.level", "debug"}, 1, {});
  exact({"Settings", "get", "system.log.level"}, "info\n");

  // A key no domain owns, and a key its domain declares nothing for.
  expect({"Settings", "get", "nothing.here"}, 1, {});
  expect({"Settings", "describe", "system.display.nonesuch"}, 1, {});

  // A write outside the schema's range must not reach the file.
  expect({"Settings", "set", "system.display.scale", "9.0"}, 1, {});
  exact({"Settings", "get", "system.display.scale"}, "2\n");

  // And one inside it must, and must survive into the next process.
  expect({"Settings", "set", "system.display.scale", "1.5"}, 0, {});
  exact({"Settings", "get", "system.display.scale"}, "1.5\n");

  // Reset drops the user layer and falls back to the schema default. Left this way on purpose: the
  // home volume keeps its writes across runs, so a test that set a scale and stopped would change
  // every boot after it.
  expect({"Settings", "reset", "system.display.scale"}, 0, {});
  exact({"Settings", "get", "system.display.scale"}, "2\n");

  return failures;
}

// A store that follows its user file. Writing the file directly, the Settings command changing it
// from another process, and removing it all reach the store's subscribers; a file that will not
// load is reported and changes nothing. Starts with neither the file nor, where no other domain
// keeps one there, its directory. See library/settings.md.
static desktop::base::Task settingsCaller(desktop::base::Executor &executor, int &failures) {
  const std::string file = "/Home/Settings/System/Display.toml";
  (void)std::remove(file.c_str());
  (void)::rmdir("/Home/Settings/System");

  desktop::settings::Diagnostic error;
  auto store = desktop::settings::domain::open({}, "system.display", error);
  if (!store) {
    desktop::base::logError("  the display settings would not open: %s", error.format().c_str());
    ++failures;
    executor.stop();
    co_return;
  }

  std::vector<double> heard;
  store->subscribe("scale", [&heard](std::string_view, const desktop::settings::Value *,
                                     const desktop::settings::Value *after) {
    heard.push_back((after && after->isNumber()) ? after->asNumber() : -1.0);
  });

  unsigned refused = 0;
  desktop::settings::Watcher watcher(
      executor, *store, {}, "system.display",
      [&refused](const desktop::settings::Diagnostic &) { ++refused; });

  auto timer = desktop::base::Timer::create();
  auto sleep = [&](uint64_t microseconds) -> desktop::base::Async<bool> {
    timer.set(desktop::kSystemCallTimerRelative, microseconds);
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    co_return true;
  };

  // Waits for what was heard to reach `wanted`, then a little longer to see that it goes no
  // further.
  auto expect = [&](std::vector<double> wanted, unsigned wantedRefused,
                    const char *after) -> desktop::base::Async<bool> {
    for (unsigned waited = 0;
         ((heard.size() < wanted.size()) || (refused < wantedRefused)) && (waited < 300);
         ++waited) {
      (void)co_await sleep(10000);
    }
    (void)co_await sleep(400000);
    if ((heard != wanted) || (refused != wantedRefused)) {
      std::string values;
      for (auto value : heard) {
        values += " " + std::to_string(value);
      }
      desktop::base::logError("  after %s, subscribers heard%s and %u reload(s) failed.", after,
                              values.c_str(), refused);
      ++failures;
      heard = std::move(wanted);
      refused = wantedRefused;
    }
    co_return true;
  };

  auto write = [&file](const char *text) {
    std::ofstream written(file, std::ios::trunc);
    written << text;
  };

  (void)co_await expect({}, 0, "starting with no user file");

  ::mkdir("/Home/Settings", 0700);
  ::mkdir("/Home/Settings/System", 0700);
  write("scale = 1.5\n");
  (void)co_await expect({1.5}, 0, "writing the user file");

  long code = -1;
  (void)runToybox({"Settings", "set", "system.display.scale", "1.25"}, code, failures);
  failures += code != 0;
  (void)co_await expect({1.5, 1.25}, 0, "Settings set in another process");

  write("scale = \n");
  (void)co_await expect({1.5, 1.25}, 1, "writing a file that does not parse");

  write("scale = 9.0\n");
  (void)co_await expect({1.5, 1.25}, 2, "writing a value the schema refuses");

  const auto *kept = store->get("scale");
  if (!kept || !kept->isNumber() || (kept->asNumber() != 1.25)) {
    desktop::base::logError("  a refused file changed the store.");
    ++failures;
  }

  // Left removed, as useSettingsCommand leaves it: the home volume keeps its writes across boots.
  (void)std::remove(file.c_str());
  (void)co_await expect({1.5, 1.25, 2.0}, 2, "removing the user file");

  executor.stop();
}

static int followsSettings() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  executor.spawn(settingsCaller(executor, failures));
  executor.run();
  return failures;
}

// Ends a run that has stopped waiting for the keyboard.
//
// A pager that cannot reach the terminal reads end of file instead of a keypress, and upstream more
// answers that by redrawing its prompt rather than by stopping -- which is a redraw loop as fast as
// the channel will carry it. Nothing scripted here draws a megabyte, so the capture is what says
// the run has gone wrong, and ending it makes the suite fail with what was drawn instead of hanging
// until the whole boot is killed.
static desktop::base::Task watchTerminalRun(desktop::base::Executor &executor,
                                            const TerminalStream &terminal,
                                            desktop::ProcessHandle child) {
  constexpr size_t kRunaway = 1u << 20;

  auto timer = desktop::base::Timer::create();
  while (terminal.captured().size() < kRunaway) {
    timer.set(desktop::kSystemCallTimerRelative, 250000);
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
  }

  (void)desktop::base::processTerminate(child, 141);
}

// Runs a Toybox command with a terminal on both sides. The same service backs the two channels,
// just as the console's keyboard and screen are one terminal reached through separate descriptor
// handles. `typed` is the deterministic keyboard script and the returned text is what it drew.
static desktop::base::Task
toyboxTerminalLauncher(desktop::base::Executor &executor, desktop::rpc::Loader::Client &loader,
                       desktop::ChannelHandle input, desktop::ChannelHandle output,
                       const std::vector<std::string> &command, long &code, int &failures,
                       const TerminalStream *watched = nullptr) {
  auto request = loader.launchRequest();
  request.setName(command.front().c_str());

  auto arguments = request.initArguments(static_cast<unsigned>(command.size()));
  for (unsigned i = 0; i < arguments.size(); ++i) {
    arguments.set(i, command[i].c_str());
  }

  auto environment = request.initEnvironment(3);
  environment.set(0, "PATH=/Desktop/Apps");
  environment.set(1, "TERM=xterm-256color");
  environment.set(2, "TMPDIR=/Volumes/Data/toys");
  request.handles.standardIn = desktop::base::ChannelRef(input);
  request.handles.standardOut = desktop::base::ChannelRef(output);

  desktop::ChannelHandle errors;
  if (desktop::base::handleDuplicate(output, desktop::ChannelRights::kAll, &errors) ==
      desktop::SystemCallError::kSuccess) {
    request.handles.standardError = desktop::base::ChannelRef(errors);
  }

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching interactive toybox failed with %ld.\n",
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};
  if (watched) {
    executor.spawn(watchTerminalRun(executor, *watched, child.handle()));
  }

  if (co_await desktop::base::Awaitable(executor, child.handle()) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  waiting for interactive toybox failed.\n");
    ++failures;
  } else {
    desktop::base::processGetExitCode(child.handle(), &code);
  }
  executor.stop();
}

static std::string runToyboxTerminal(const std::vector<std::string> &command, std::string typed,
                                     long &code, int &failures) {
  desktop::ChannelHandle channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    ++failures;
    return {};
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    ++failures;
    desktop::base::handleClose(channel);
    return {};
  }

  TerminalStream terminal(executor, std::move(typed));
  auto input = desktop::base::Channel::create();
  auto output = desktop::base::Channel::create();
  desktop::rpc::Stream::Server inputServer(executor, input.first.handle(), terminal);
  desktop::rpc::Stream::Server outputServer(executor, output.first.handle(), terminal);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(toyboxTerminalLauncher(executor, loader, input.second.release(),
                                        output.second.release(), command, code, failures));
  executor.run();
  desktop::base::handleClose(channel);
  return terminal.captured();
}

// Runs a Toybox command the way a shell pipeline runs one: bytes on standard input from something
// that is not a terminal, and the terminal on the other two descriptors.
//
// What it proves is /dev/tty. `command | more` leaves the pager with a pipe on descriptor zero, so
// the keyboard it opens its controlling terminal to read a keypress from is the stream it is
// printing to and nothing else.
static std::string runToyboxPiped(const std::vector<std::string> &command, std::string piped,
                                  std::string typed, long &code, int &failures) {
  desktop::ChannelHandle channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    ++failures;
    return {};
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    ++failures;
    desktop::base::handleClose(channel);
    return {};
  }

  CannedStream piping(std::move(piped));
  TerminalStream terminal(executor, std::move(typed));
  auto input = desktop::base::Channel::create();
  auto output = desktop::base::Channel::create();
  desktop::rpc::Stream::Server inputServer(executor, input.first.handle(), piping);
  desktop::rpc::Stream::Server outputServer(executor, output.first.handle(), terminal);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(toyboxTerminalLauncher(executor, loader, input.second.release(),
                                        output.second.release(), command, code, failures,
                                        &terminal));
  executor.run();
  desktop::base::handleClose(channel);
  return terminal.captured();
}

// The toybox port. Each of these is chosen for a part of the system it is the only proof of, not
// for the command itself -- see ports/toybox/README.md.
static int useToybox() {
  debugf("Running toybox commands through the Loader:\n");

  int failures = 0;

  struct Expectation {
    const char *what;
    std::vector<std::string> command;
    const char *contains;
    long code;
  };

  const Expectation expectations[] = {
      // Dispatch on argv[1], and that arguments reach the command.
      {"echo", {"toybox", "echo", "toybox-is-running"}, "toybox-is-running", 0},

      // A command that reads a file, which is a mapping and a memcpy rather than a system call.
      {"cat", {"toybox", "cat", "/Desktop/Settings/System/Log.json"}, "\"level\"", 0},

      // Listing a directory, which is the namespace walked a component at a time.
      {"ls", {"toybox", "ls", "/Desktop/Apps"}, "toybox", 0},

      // **The one that proves the links.** No "toybox" in front of it: the Loader is asked for
      // /Desktop/Apps/ls, walks the link there to the multicall binary, and the binary decides it
      // is ls because that is the name it was entered under.
      {"ls under its own name", {"ls", "/Desktop/Apps"}, "whoami", 0},

      // **The one that proves openat().** find walks with lib/dirtree.c, which opens each
      // directory relative to its parent's descriptor and fstatat()s each entry against it. Before
      // the Openat sysdep and fsfd_target::fd_path this reported nothing but an error.
      {"find", {"toybox", "find", "/Desktop/Settings"}, "/Desktop/Settings/System/Log.json", 0},

      // **The one that proves the Sleep sysdep.** mlibc does not fall back to ENOSYS for this one:
      // without the sysdep, nanosleep() reaches __ensure() and kills the process.
      {"sleep", {"toybox", "sleep", "0.05"}, "", 0},

      // An exit status, which is what a shell reads back from $?.
      {"false", {"toybox", "false"}, "", 1},

      // **The ones that prove writing.** A command that makes a file, one that reads it back, and
      // one that takes it away -- and the same commands refused on /Desktop, which is the system's
      // own install and is mounted read-only.
      {"mkdir", {"toybox", "mkdir", "/Volumes/Data/toys"}, "", 0},
      {"cp",
       {"toybox", "cp", "/Desktop/Settings/System/Log.json", "/Volumes/Data/toys/copied"},
       "",
       0},
      {"cp preserving an empty xattr set",
       {"toybox", "cp", "--preserve=xattr", "/Desktop/Settings/System/Log.json",
        "/Volumes/Data/toys/preserved"},
       "",
       0},
      {"recursive cp",
       {"toybox", "cp", "-r", "/Desktop/Settings", "/Volumes/Data/toys/configuration"},
       "",
       0},
      {"mv", {"toybox", "mv", "/Volumes/Data/toys/copied", "/Volumes/Data/toys/moved"}, "", 0},
      {"mkdir for cross-directory mv", {"toybox", "mkdir", "/Volumes/Data/toys/below"}, "", 0},
      {"cross-directory mv",
       {"toybox", "mv", "/Volumes/Data/toys/moved", "/Volumes/Data/toys/below/moved"},
       "",
       0},
      {"install",
       {"toybox", "install", "/Desktop/Settings/System/Log.json", "/Volumes/Data/toys/installed"},
       "",
       0},
      {"install directory", {"toybox", "install", "-d", "/Volumes/Data/toys/installed-dir"}, "", 0},
      {"touch", {"toybox", "touch", "-d", "@946684802", "/Volumes/Data/toys/touched"}, "", 0},
      {"touch timestamp",
       {"toybox", "stat", "-c", "%Y", "/Volumes/Data/toys/touched"},
       "946684802",
       0},
      {"cp preserved timestamp",
       {"toybox", "cp", "-p", "/Volumes/Data/toys/touched", "/Volumes/Data/toys/cp-time"},
       "",
       0},
      {"cp timestamp",
       {"toybox", "stat", "-c", "%Y", "/Volumes/Data/toys/cp-time"},
       "946684802",
       0},
      {"install preserved timestamp",
       {"toybox", "install", "-p", "/Volumes/Data/toys/touched", "/Volumes/Data/toys/install-time"},
       "",
       0},
      {"install timestamp",
       {"toybox", "stat", "-c", "%Y", "/Volumes/Data/toys/install-time"},
       "946684802",
       0},
      {"readlink", {"toybox", "readlink", "/Desktop/Test/Relative.txt"}, "Sectors.txt", 0},
      {"dd",
       {"toybox", "dd", "if=/Desktop/Test/Sectors.txt", "of=/Volumes/Data/toys/dd.out", "bs=512",
        "count=2", "status=none"},
       "",
       0},
      {"dd size", {"toybox", "stat", "-c", "%s", "/Volumes/Data/toys/dd.out"}, "1024", 0},
      {"split",
       {"toybox", "split", "-b", "512", "/Volumes/Data/toys/dd.out", "/Volumes/Data/toys/part"},
       "",
       0},
      {"split output", {"toybox", "ls", "/Volumes/Data/toys"}, "partab", 0},
      {"shuf", {"toybox", "shuf", "-e", "-n", "1", "alpha", "beta"}, "", 0},
      {"truncate", {"toybox", "truncate", "-s", "40", "/Volumes/Data/toys/made"}, "", 0},
      {"ls after truncate", {"toybox", "ls", "/Volumes/Data/toys"}, "made", 0},
      {"stat", {"toybox", "stat", "-c", "%s", "/Volumes/Data/toys/made"}, "40", 0},
      {"rm", {"toybox", "rm", "/Volumes/Data/toys/made"}, "", 0},
      {"rm copied trees",
       {"toybox", "rm", "-rf", "/Volumes/Data/toys/preserved", "/Volumes/Data/toys/configuration",
        "/Volumes/Data/toys/below", "/Volumes/Data/toys/installed",
        "/Volumes/Data/toys/installed-dir", "/Volumes/Data/toys/dd.out",
        "/Volumes/Data/toys/partaa", "/Volumes/Data/toys/partab", "/Volumes/Data/toys/touched",
        "/Volumes/Data/toys/cp-time", "/Volumes/Data/toys/install-time"},
       "",
       0},
      {"rmdir", {"toybox", "rmdir", "/Volumes/Data/toys"}, "", 0},

      // And refused where nothing may be written. A read-only mount answering "no" is what it is
      // for, so this is the check that /Desktop really is one.
      {"mkdir on the system volume", {"toybox", "mkdir", "/Desktop/nothing"}, "", 1},
      {"truncate on the system volume",
       {"toybox", "truncate", "-s", "1", "/Desktop/nothing"},
       "",
       1},
  };

  // Whatever a previous boot left behind: the data volume is not remade between them, and a
  // directory that is already there is a mkdir that fails. Neither of these is expected to succeed,
  // so what they report goes nowhere.
  long left = 0;
  int ignored = 0;
  runToybox({"toybox", "rm", "-rf", "/Volumes/Data/toys"}, left, ignored);

  // A modification time that came off the volume. mkfatimage writes the records, so what the date
  // is depends on when the image was built -- but it cannot be 1980, which is what a zero record
  // decodes to and what every file reported before the format carried times at all.
  long dated = -1;
  auto listing =
      runToybox({"toybox", "ls", "-l", "/Desktop/Settings/System/Log.json"}, dated, failures);
  if (dated) {
    desktop::base::logError("toybox ls -l exited with %ld.", dated);
    ++failures;
  } else if (listing.find("1980") != std::string::npos) {
    desktop::base::logError("toybox ls -l reported an epoch date, so the file has no time: %.*s",
                            static_cast<int>(listing.size()), listing.data());
    ++failures;
  }

  for (const auto &expectation : expectations) {
    long code = -1;
    auto text = runToybox(expectation.command, code, failures);

    // logError rather than debugf for the failures: a debug line is filtered out of the log at
    // the level the system boots with, and a check that says nothing about why it failed is a
    // check somebody has to reproduce by hand.
    if (code != expectation.code) {
      desktop::base::logError("toybox %s exited with %ld rather than %ld, saying: %.*s",
                              expectation.what, code, expectation.code,
                              static_cast<int>(text.size()), text.data());
      ++failures;
    }

    if (*expectation.contains && (text.find(expectation.contains) == std::string::npos)) {
      desktop::base::logError("toybox %s output did not contain \"%s\", it was: %.*s",
                              expectation.what, expectation.contains, static_cast<int>(text.size()),
                              text.data());
      ++failures;
    }
  }

  // Dynamic-name commands need their output fed into the next check, so they sit outside the
  // static expectation table. TMPDIR points at this isolated directory for every Toybox launch.
  long dynamicCode = -1;
  auto dynamicRoot = std::string("/Volumes/Data/toys");
  runToybox({"toybox", "mkdir", dynamicRoot}, dynamicCode, failures);
  if (dynamicCode) {
    desktop::base::logError("toybox mktemp fixture mkdir exited with %ld.", dynamicCode);
    ++failures;
  }

  auto oneLine = [](std::string text) {
    while (!text.empty() && ((text.back() == '\n') || (text.back() == '\r'))) {
      text.pop_back();
    }
    return text;
  };

  auto temporary = oneLine(runToybox({"toybox", "mktemp"}, dynamicCode, failures));
  struct stat temporaryInfo = {};
  if (dynamicCode || !temporary.starts_with(dynamicRoot + "/tmp.") ||
      stat(temporary.c_str(), &temporaryInfo) || !S_ISREG(temporaryInfo.st_mode)) {
    desktop::base::logError("toybox mktemp did not create a regular file in TMPDIR: %s",
                            temporary.c_str());
    ++failures;
  }

  auto temporaryDirectory = oneLine(runToybox(
      {"toybox", "mktemp", "-d", "-p", dynamicRoot, "dir.XXXXXX"}, dynamicCode, failures));
  if (dynamicCode || !temporaryDirectory.starts_with(dynamicRoot + "/dir.") ||
      stat(temporaryDirectory.c_str(), &temporaryInfo) || !S_ISDIR(temporaryInfo.st_mode)) {
    desktop::base::logError("toybox mktemp -d did not create a directory: %s",
                            temporaryDirectory.c_str());
    ++failures;
  }

  auto unused = oneLine(runToybox({"toybox", "mktemp", "-u", "-p", dynamicRoot, "unused.XXXXXX"},
                                  dynamicCode, failures));
  errno = 0;
  if (dynamicCode || !unused.starts_with(dynamicRoot + "/unused.") ||
      !stat(unused.c_str(), &temporaryInfo) || (errno != ENOENT)) {
    desktop::base::logError("toybox mktemp -u created its proposed name or returned a bad one: %s",
                            unused.c_str());
    ++failures;
  }

  auto passwords = runToybox({"toybox", "pwgen", "-1", "12", "3"}, dynamicCode, failures);
  size_t passwordAt = 0;
  unsigned passwordCount = 0;
  auto passwordsValid = dynamicCode == 0;
  while (passwordAt < passwords.size()) {
    auto end = passwords.find('\n', passwordAt);
    if (end == std::string::npos) {
      end = passwords.size();
    }
    passwordsValid = passwordsValid && (end - passwordAt == 12);
    ++passwordCount;
    passwordAt = end + (end < passwords.size());
  }
  if (!passwordsValid || (passwordCount != 3)) {
    desktop::base::logError("toybox pwgen did not produce three 12-character passwords: %.*s",
                            static_cast<int>(passwords.size()), passwords.data());
    ++failures;
  }

  auto writeFixture = [&failures](const std::string &path, std::string_view contents) {
    auto descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if ((descriptor < 0) ||
        (write(descriptor, contents.data(), contents.size()) !=
         static_cast<ssize_t>(contents.size())) ||
        close(descriptor)) {
      desktop::base::logError("Could not write Toybox terminal fixture %s: %s.", path.c_str(),
                              strerror(errno));
      ++failures;
      if (descriptor >= 0) {
        close(descriptor);
      }
      return false;
    }
    return true;
  };

  std::string pages;
  for (unsigned line = 0; line < 30; ++line) {
    pages += "page-line-" + std::to_string(line) + "\n";
  }
  auto morePath = dynamicRoot + "/more.txt";
  if (writeFixture(morePath, pages)) {
    auto shown = runToyboxTerminal({"toybox", "more", morePath}, "q", dynamicCode, failures);
    if (dynamicCode || (shown.find("page-line-0") == std::string::npos) ||
        (shown.find("--More--") == std::string::npos)) {
      desktop::base::logError("toybox more did not page and quit through /dev/tty: %.*s",
                              static_cast<int>(shown.size()), shown.data());
      ++failures;
    }
  }

  // The same pager with the pipe a shell gives it: `command | more` puts a pipe on descriptor zero,
  // and the keypress that turns the page has to come from the terminal it is drawing on. Reading
  // descriptor zero for it instead reaches end of file, which more answers by redrawing its prompt
  // forever -- the hint line below is what that looks like, so its absence is the assertion.
  auto piped = runToyboxPiped({"toybox", "more"}, pages, "q", dynamicCode, failures);
  if (dynamicCode || (piped.find("page-line-0") == std::string::npos) ||
      (piped.find("--More--") == std::string::npos) ||
      (piped.find("Enter:Next line") != std::string::npos)) {
    desktop::base::logError("toybox more did not reach /dev/tty with a pipe on its input: %.*s",
                            static_cast<int>(piped.size()), piped.data());
    ++failures;
  }

  auto viPath = dynamicRoot + "/vi.txt";
  if (writeFixture(viPath, "old\n")) {
    auto shown = runToyboxTerminal({"toybox", "vi", viPath}, "iNEW \33ZZ", dynamicCode, failures);
    char changed[32] = {};
    auto descriptor = open(viPath.c_str(), O_RDONLY);
    auto changedSize = descriptor < 0 ? -1 : read(descriptor, changed, sizeof(changed));
    if (descriptor >= 0) {
      close(descriptor);
    }
    if (dynamicCode || (changedSize != 8) || memcmp(changed, "NEW old\n", 8)) {
      desktop::base::logError("toybox vi did not save its scripted edit (exit %ld, size %ld): %.*s",
                              dynamicCode, static_cast<long>(changedSize),
                              static_cast<int>(shown.size()), shown.data());
      ++failures;
    }
  }

  auto hexPath = dynamicRoot + "/hex.bin";
  if (writeFixture(hexPath, "0123456789abcdef0123456789abcdef")) {
    // Move right with an escape sequence, replace the selected byte with 0x41, then quit.
    auto shown =
        runToyboxTerminal({"toybox", "hexedit", hexPath}, "\33[C41q", dynamicCode, failures);
    char changed[2] = {};
    auto descriptor = open(hexPath.c_str(), O_RDONLY);
    auto changedSize = descriptor < 0 ? -1 : read(descriptor, changed, sizeof(changed));
    if (descriptor >= 0) {
      close(descriptor);
    }
    if (dynamicCode || (changedSize != 2) || (changed[0] != '0') || (changed[1] != 'A')) {
      desktop::base::logError(
          "toybox hexedit did not apply a byte edit after an arrow key (exit %ld): %.*s",
          dynamicCode, static_cast<int>(shown.size()), shown.data());
      ++failures;
    }
  }

  runToybox({"toybox", "rm", "-rf", dynamicRoot}, dynamicCode, failures);
  if (dynamicCode) {
    desktop::base::logError("toybox mktemp fixture cleanup exited with %ld.", dynamicCode);
    ++failures;
  }

  return failures;
}

// Launches cat with independent input and output streams, then waits until every byte it printed
// has arrived back at this process. Asked for by the name the link carries rather than through the
// multicall binary, so argv[0] is what tells toybox which command it is.
static desktop::base::Task stdinLauncher(desktop::base::Executor &executor,
                                         desktop::rpc::Loader::Client &loader,
                                         desktop::ChannelHandle input,
                                         desktop::ChannelHandle output, int &failures) {
  auto request = loader.launchRequest();
  request.setName("cat");
  request.handles.standardIn = desktop::base::ChannelRef(input);
  request.handles.standardOut = desktop::base::ChannelRef(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching cat with redirected input failed with %ld.\n",
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};
  auto ended = co_await desktop::base::Awaitable(executor, child.handle());
  if (ended != desktop::SystemCallError::kSuccess) {
    debugf("  waiting for cat failed with %ld.\n", static_cast<long>(ended));
    ++failures;
  } else if (child.exitCode() != 0) {
    debugf("  cat exited with %ld.\n", child.exitCode());
    ++failures;
  }

  executor.stop();
}

// Exercises fd 0 all the way through libc: a program that reads standard input until it ends and
// writes what it read to standard output, with both descriptors served by this process. The input
// is fixed so the system test never waits for a person, while the console's real keyboard path can
// be exercised independently in QEMU.
static int useInputRedirection() {
  debugf("Launching cat with input and output pointed back at this program:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  constexpr const char *kLine = "a line supplied through stdin\n";
  auto input = desktop::base::Channel::create();
  auto output = desktop::base::Channel::create();
  CannedStream canned(kLine);
  CapturedStream captured;
  desktop::rpc::Stream::Server inputServer(executor, input.first.handle(), canned);
  desktop::rpc::Stream::Server outputServer(executor, output.first.handle(), captured);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  int failures = 0;
  executor.spawn(
      stdinLauncher(executor, loader, input.second.release(), output.second.release(), failures));
  executor.run();
  desktop::base::handleClose(channel);

  if (captured.captured() != kLine) {
    debugf("  cat returned %llu bytes instead of the expected %llu.\n",
           static_cast<unsigned long long>(captured.captured().size()),
           static_cast<unsigned long long>(strlen(kLine)));
    ++failures;
  }

  return failures;
}

// Exercises the part of Console that turns key events into echoed, canonical lines. It is ordinary
// code rather than a device test, so every editing rule is deterministic and needs no QEMU input.
static int useConsoleInput() {
  desktop::console::Input input;
  int failures = 0;

  auto accept = [&](::Key key, ::KeyAction action, const char *expected) {
    auto echo = input.accept(key, action);
    if (echo != expected) {
      debugf("  key %u action %u echoed %llu byte(s), expected %llu.\n", static_cast<unsigned>(key),
             static_cast<unsigned>(action), static_cast<unsigned long long>(echo.size()),
             static_cast<unsigned long long>(strlen(expected)));
      ++failures;
    }
  };

  accept(::Key::BACKSPACE, ::KeyAction::PRESS, "");
  accept(::Key::A, ::KeyAction::PRESS, "a");
  accept(::Key::A, ::KeyAction::RELEASE, "");
  accept(::Key::LEFT_SHIFT, ::KeyAction::PRESS, "");
  accept(::Key::B, ::KeyAction::PRESS, "B");
  accept(::Key::LEFT_SHIFT, ::KeyAction::RELEASE, "");
  accept(::Key::CAPS_LOCK, ::KeyAction::PRESS, "");
  accept(::Key::CAPS_LOCK, ::KeyAction::REPEAT, "");
  accept(::Key::C, ::KeyAction::PRESS, "C");
  accept(::Key::RIGHT_SHIFT, ::KeyAction::PRESS, "");
  accept(::Key::D, ::KeyAction::PRESS, "d");
  accept(::Key::DIGIT1, ::KeyAction::PRESS, "!");
  accept(::Key::RIGHT_SHIFT, ::KeyAction::RELEASE, "");
  accept(::Key::TAB, ::KeyAction::PRESS, "\t");

  // Move back, blank the cell, move back again. The screen's backspace moves and does not erase,
  // because that is what a terminal's does and what a line editor needs.
  accept(::Key::BACKSPACE, ::KeyAction::PRESS, "\b \b");
  accept(::Key::A, ::KeyAction::REPEAT, "A");
  accept(::Key::UNKNOWN, ::KeyAction::PRESS, "");

  if (input.readable() || !input.read(128).empty()) {
    debugf("  an uncommitted line was readable.\n");
    ++failures;
  }

  accept(::Key::ENTER, ::KeyAction::PRESS, "\n");
  if (!input.readable() || !input.read(0).empty() || (input.read(3) != "aBC") ||
      (input.read(128) != "d!A\n") || input.readable()) {
    debugf("  the committed line did not survive partial reads.\n");
    ++failures;
  }

  // A large read stops at one canonical line rather than joining the next one to it.
  accept(::Key::X, ::KeyAction::PRESS, "X");
  accept(::Key::ENTER, ::KeyAction::PRESS, "\n");
  accept(::Key::Y, ::KeyAction::PRESS, "Y");
  accept(::Key::ENTER, ::KeyAction::PRESS, "\n");
  if ((input.read(128) != "X\n") || (input.read(128) != "Y\n")) {
    debugf("  one read crossed a canonical line boundary.\n");
    ++failures;
  }

  // A key that needs a cursor does nothing to a line the console is editing, and neither does an
  // ordinary one held with Control.
  accept(::Key::UP, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS, "");
  accept(::Key::L, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE, "");
  if (input.readable()) {
    debugf("  a key with no line meaning committed a line.\n");
    ++failures;
  }

  // Canonical Ctrl-D commits an unterminated partial line, and on an empty line supplies exactly
  // one zero-length read rather than closing the terminal forever.
  desktop::console::Input eof;
  eof.accept(::Key::A, ::KeyAction::PRESS);
  eof.accept(::Key::B, ::KeyAction::PRESS);
  eof.accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS);
  eof.accept(::Key::D, ::KeyAction::PRESS);
  eof.accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE);
  if (!eof.readable() || (eof.read(64) != "ab") || eof.readable()) {
    debugf("  canonical Ctrl-D did not commit an unterminated line.\n");
    ++failures;
  }

  eof.accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS);
  eof.accept(::Key::D, ::KeyAction::PRESS);
  eof.accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE);
  if (!eof.readable() || !eof.read(64).empty() || eof.readable()) {
    debugf("  canonical Ctrl-D was not a one-shot empty read.\n");
    ++failures;
  }
  eof.accept(::Key::C, ::KeyAction::PRESS);
  eof.accept(::Key::ENTER, ::KeyAction::PRESS);
  if (eof.read(64) != "c\n") {
    debugf("  input did not resume after canonical Ctrl-D.\n");
    ++failures;
  }

  // ISIG Ctrl-C is an event, flushes pending input and echoes visibly in canonical mode.
  desktop::console::Input interrupted;
  interrupted.accept(::Key::A, ::KeyAction::PRESS);
  interrupted.accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS);
  if ((interrupted.accept(::Key::C, ::KeyAction::PRESS) != "^C\n") ||
      !interrupted.takeInterrupt() || interrupted.takeInterrupt() || interrupted.readable()) {
    debugf("  canonical Ctrl-C did not flush input and produce one interrupt event.\n");
    ++failures;
  }
  interrupted.accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE);

  desktop::console::Input bounded;
  for (size_t i = 0; i < desktop::console::Input::kMaximumLine - 1; ++i) {
    if (bounded.accept(::Key::A, ::KeyAction::PRESS) != "a") {
      ++failures;
      break;
    }
  }
  if (!bounded.accept(::Key::A, ::KeyAction::PRESS).empty() ||
      (bounded.accept(::Key::ENTER, ::KeyAction::PRESS) != "\n") ||
      (bounded.read(desktop::console::Input::kMaximumLine).size() !=
       desktop::console::Input::kMaximumLine)) {
    debugf("  the canonical line bound was not enforced at %llu bytes.\n",
           static_cast<unsigned long long>(desktop::console::Input::kMaximumLine));
    ++failures;
  }

  return failures;
}

// The other discipline: a key at a time, the sequences services/terminal.md names, and the mode
// carrying what was typed while it changed.
static int useConsoleModes() {
  desktop::console::Input input;
  int failures = 0;

  auto accept = [&](::Key key, ::KeyAction action, const char *expected) {
    auto echo = input.accept(key, action);
    if (echo != expected) {
      debugf("  key %u action %u echoed %llu byte(s), expected %llu.\n", static_cast<unsigned>(key),
             static_cast<unsigned>(action), static_cast<unsigned long long>(echo.size()),
             static_cast<unsigned long long>(strlen(expected)));
      ++failures;
    }
  };

  auto reads = [&](const char *expected) {
    auto data = input.read(64);
    if (data != std::string(expected)) {
      debugf("  read %llu byte(s), expected %llu.\n", static_cast<unsigned long long>(data.size()),
             static_cast<unsigned long long>(strlen(expected)));
      ++failures;
    }
  };

  if (!input.mode().canonical || !input.mode().echo) {
    debugf("  a console did not start out editing lines.\n");
    ++failures;
  }

  desktop::console::Mode raw;
  raw.canonical = false;
  input.setMode(raw);

  // Echoed while echo is on, because that is what a terminal does when nobody has told it not to.
  accept(::Key::A, ::KeyAction::PRESS, "a");
  if (!input.readable()) {
    debugf("  a key was not readable until Enter, in raw mode.\n");
    ++failures;
  }
  reads("a");

  raw.echo = false;
  input.setMode(raw);
  accept(::Key::B, ::KeyAction::PRESS, "");

  // What the arrows are, which is the whole of what this is for.
  accept(::Key::UP, ::KeyAction::PRESS, "");
  accept(::Key::DOWN, ::KeyAction::PRESS, "");
  accept(::Key::RIGHT, ::KeyAction::PRESS, "");
  accept(::Key::LEFT, ::KeyAction::PRESS, "");
  reads("b\33[A\33[B\33[C\33[D");

  accept(::Key::HOME, ::KeyAction::PRESS, "");
  accept(::Key::END, ::KeyAction::PRESS, "");
  accept(::Key::DELETE, ::KeyAction::PRESS, "");
  accept(::Key::ESCAPE, ::KeyAction::PRESS, "");
  reads("\33[H\33[F\33[3~\33");

  // Enter is the carriage return a keyboard sends, Backspace is delete, and Control is the two bits
  // that make a letter printable taken back off.
  accept(::Key::ENTER, ::KeyAction::PRESS, "");
  accept(::Key::BACKSPACE, ::KeyAction::PRESS, "");
  accept(::Key::TAB, ::KeyAction::PRESS, "");
  reads("\r\177\t");

  accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS, "");
  accept(::Key::A, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_SHIFT, ::KeyAction::PRESS, "");
  accept(::Key::E, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_SHIFT, ::KeyAction::RELEASE, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE, "");
  accept(::Key::LEFT_ALT, ::KeyAction::PRESS, "");
  accept(::Key::F, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_ALT, ::KeyAction::RELEASE, "");
  reads("\1\5\33f");

  // Ctrl-D remains the VEOF byte in raw mode, where ZLE interprets it itself.
  accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS, "");
  accept(::Key::D, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE, "");
  reads("\4");

  // Turning ISIG off makes Ctrl-C an ordinary control byte rather than a terminal event.
  raw.signals = false;
  input.setMode(raw);
  accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS, "");
  accept(::Key::C, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE, "");
  reads("\3");
  if (input.takeInterrupt()) {
    debugf("  raw Ctrl-C produced an interrupt while ISIG was disabled.\n");
    ++failures;
  }

  raw.signals = true;
  input.setMode(raw);
  accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS, "");
  accept(::Key::C, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE, "");
  if (!input.takeInterrupt() || input.readable()) {
    debugf("  raw Ctrl-C was not intercepted while ISIG was enabled.\n");
    ++failures;
  }

  // Ctrl-Space is the character the others are named after, and a byte of zero is a byte like any
  // other.
  accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS, "");
  accept(::Key::SPACE, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE, "");
  if (input.read(64) != std::string(1, '\0')) {
    debugf("  Control and Space did not make a null.\n");
    ++failures;
  }

  // What was typed while the discipline changed was typed at this terminal, in both directions.
  desktop::console::Input carried;
  carried.accept(::Key::L, ::KeyAction::PRESS);
  carried.accept(::Key::S, ::KeyAction::PRESS);
  carried.accept(::Key::ENTER, ::KeyAction::PRESS);
  carried.accept(::Key::X, ::KeyAction::PRESS);
  carried.setMode(raw);
  if (!carried.readable() || (carried.read(64) != "ls\nx")) {
    debugf("  a line typed ahead did not survive the mode changing to raw.\n");
    ++failures;
  }

  carried.accept(::Key::Y, ::KeyAction::PRESS);
  carried.accept(::Key::ENTER, ::KeyAction::PRESS);
  carried.accept(::Key::Z, ::KeyAction::PRESS);
  carried.setMode({});
  if (!carried.readable() || (carried.read(64) != "y\n") || carried.readable()) {
    debugf("  a line typed ahead did not survive the mode changing back.\n");
    ++failures;
  }

  return failures;
}

// A screen made of characters, which is what an escape sequence means once the pixels are taken
// out of it. Small enough that a wrap and a clamp are two or three characters away.
class TextSurface : public desktop::console::Surface {
public:
  TextSurface(unsigned columns, unsigned rows)
      : columns_(columns), rows_(rows), cells_(static_cast<size_t>(columns) * rows, ' '),
        foregrounds_(static_cast<size_t>(columns) * rows, kDefaultForeground),
        backgrounds_(static_cast<size_t>(columns) * rows, kDefaultBackground) {}

  void put(char character) override {
    switch (character) {
    case '\n':
      x_ = 0;
      down();
      return;
    case '\r':
      x_ = 0;
      return;
    case '\b':
      if (x_) {
        --x_;
      } else if (y_) {
        --y_;
        x_ = columns_ - 1;
      }
      return;
    default:
      break;
    }

    auto at = y_ * columns_ + x_;
    cells_[at] = character;
    foregrounds_[at] = foreground_;
    backgrounds_[at] = background_;
    if (++x_ >= columns_) {
      x_ = 0;
      down();
    }
  }

  void moveBy(int columns, int rows) override {
    auto column = static_cast<long>(x_) + columns;
    auto row = static_cast<long>(y_) + rows;
    x_ = clamp(column, columns_);
    y_ = clamp(row, rows_);
  }

  void moveTo(unsigned row, unsigned column) override {
    x_ = clamp(static_cast<long>(column), columns_);
    y_ = clamp(static_cast<long>(row), rows_);
  }

  void moveToColumn(unsigned column) override { x_ = clamp(static_cast<long>(column), columns_); }

  void eraseLine(desktop::console::Erase what) override {
    switch (what) {
    case desktop::console::Erase::kToEnd:
      blank(y_, x_, columns_);
      return;
    case desktop::console::Erase::kToStart:
      blank(y_, 0, x_ + 1);
      return;
    case desktop::console::Erase::kAll:
      blank(y_, 0, columns_);
      return;
    }
  }

  void eraseDisplay(desktop::console::Erase what) override {
    switch (what) {
    case desktop::console::Erase::kToEnd:
      blank(y_, x_, columns_);
      for (auto row = y_ + 1; row < rows_; ++row) {
        blank(row, 0, columns_);
      }
      return;
    case desktop::console::Erase::kToStart:
      for (unsigned row = 0; row < y_; ++row) {
        blank(row, 0, columns_);
      }
      blank(y_, 0, x_ + 1);
      return;
    case desktop::console::Erase::kAll:
      for (unsigned row = 0; row < rows_; ++row) {
        blank(row, 0, columns_);
      }
      return;
    }
  }

  void setForeground(desktop::console::Color color) override { foreground_ = color; }
  void setBackground(desktop::console::Color color) override { background_ = color; }
  void resetForeground() override { foreground_ = kDefaultForeground; }
  void resetBackground() override { background_ = kDefaultBackground; }

  std::string row(unsigned row) const {
    return std::string(cells_.data() + static_cast<size_t>(row) * columns_, columns_);
  }

  unsigned column() const { return x_; }
  unsigned line() const { return y_; }
  desktop::console::Color foreground(unsigned row, unsigned column) const {
    return foregrounds_[static_cast<size_t>(row) * columns_ + column];
  }
  desktop::console::Color background(unsigned row, unsigned column) const {
    return backgrounds_[static_cast<size_t>(row) * columns_ + column];
  }

private:
  static constexpr desktop::console::Color kDefaultForeground{0xc8, 0xc8, 0xc8};
  static constexpr desktop::console::Color kDefaultBackground{0x00, 0x00, 0x00};

  static unsigned clamp(long value, unsigned bound) {
    if (value < 0) {
      return 0;
    }
    return (static_cast<unsigned long>(value) >= bound) ? bound - 1 : static_cast<unsigned>(value);
  }

  void down() {
    if (y_ + 1 < rows_) {
      ++y_;
    }
  }

  void blank(unsigned row, unsigned from, unsigned to) {
    for (auto column = from; (column < to) && (column < columns_); ++column) {
      auto at = static_cast<size_t>(row) * columns_ + column;
      cells_[at] = ' ';
      foregrounds_[at] = foreground_;
      backgrounds_[at] = background_;
    }
  }

  unsigned columns_;
  unsigned rows_;
  unsigned x_ = 0;
  unsigned y_ = 0;
  std::vector<char> cells_;
  std::vector<desktop::console::Color> foregrounds_;
  std::vector<desktop::console::Color> backgrounds_;
  desktop::console::Color foreground_ = kDefaultForeground;
  desktop::console::Color background_ = kDefaultBackground;
};

// What a sequence means, which is the other half of a terminal and the half a line editor writes.
static int useConsoleEscapes() {
  TextSurface surface(8, 3);
  desktop::console::Escape escape(surface);
  int failures = 0;

  auto write = [&](const char *text) { escape.write(text, strlen(text)); };

  auto expect = [&](const char *what, const char *first, const char *second, unsigned column,
                    unsigned line) {
    if ((surface.row(0) != first) || (surface.row(1) != second) || (surface.column() != column) ||
        (surface.line() != line)) {
      debugf("  %s left \"%s\" / \"%s\" with the cursor at %u,%u.\n", what, surface.row(0).c_str(),
             surface.row(1).c_str(), surface.column(), surface.line());
      ++failures;
    }
  };

  write("abc");
  expect("plain text", "abc     ", "        ", 3, 0);

  // A parameter, and the one every sequence has when it has none.
  write("\33[2D");
  write("Z");
  expect("cursor left", "aZc     ", "        ", 2, 0);
  write("\33[D\33[D");
  expect("cursor left twice", "aZc     ", "        ", 0, 0);

  // Off the edge is at the edge, not past it.
  write("\33[99A");
  write("\33[99D");
  expect("motion off the screen", "aZc     ", "        ", 0, 0);

  // Where to put the next character, counted from one on the wire and from zero here.
  write("\33[2;3Hxy");
  expect("absolute motion", "aZc     ", "  xy    ", 4, 1);
  write("\33[2G-");
  expect("column motion", "aZc     ", " -xy    ", 2, 1);

  write("\33[K");
  expect("erase to end of line", "aZc     ", " -      ", 2, 1);
  write("\33[1K");
  expect("erase to the start of the line", "aZc     ", "        ", 2, 1);

  write("\33[H\33[J");
  expect("erase to end of display", "        ", "        ", 0, 0);

  // A sequence nothing implements is consumed whole rather than drawn, and so is one with a
  // private marker in it.
  write("q\33[1;2;3;4mr\33[?25ls\33Xt");
  expect("sequences nothing implements", "qrst    ", "        ", 4, 0);

  // The same sequence, delivered as the two writes a stream is entitled to be.
  write("\33[2");
  write(";2Hu");
  expect("a sequence split across writes", "qrst    ", " u      ", 2, 1);

  // And the whole screen, which is what a shell clears with.
  write("\33[2J");
  expect("erase the display", "        ", "        ", 2, 1);

  // A control character the screen has no cell for is consumed rather than drawn. The bell is the
  // one a program actually sends -- a line editor rings it when a completion has nothing to offer
  // -- and a screen that drew it would put the font's missing-glyph box in the middle of the line.
  write("\33[H\7v\1w\177x\33[K");
  expect("control characters nothing draws", "vwx     ", "        ", 3, 0);

  // The four it does know still move the cursor rather than take a column.
  write("\33[H\33[Kab\bc\rd");
  expect("the control characters a screen draws with", "dc      ", "        ", 1, 0);

  auto expectColor = [&](const char *what, unsigned row, unsigned column,
                         desktop::console::Color foreground, desktop::console::Color background) {
    if ((surface.foreground(row, column) != foreground) ||
        (surface.background(row, column) != background)) {
      auto seenForeground = surface.foreground(row, column);
      auto seenBackground = surface.background(row, column);
      debugf("  %s used foreground #%02x%02x%02x and background #%02x%02x%02x.\n", what,
             seenForeground.red, seenForeground.green, seenForeground.blue, seenBackground.red,
             seenBackground.green, seenBackground.blue);
      ++failures;
    }
  };

  constexpr desktop::console::Color defaultForeground{0xc8, 0xc8, 0xc8};
  constexpr desktop::console::Color black{0x00, 0x00, 0x00};
  constexpr desktop::console::Color red{0x80, 0x00, 0x00};
  constexpr desktop::console::Color brightBlue{0x00, 0x00, 0xff};
  constexpr desktop::console::Color cube{0xd7, 0x5f, 0xaf};
  constexpr desktop::console::Color rgb{0x12, 0x34, 0x56};

  // Basic and bright palette entries, including a style this console ignores without losing the
  // color beside it. The reset returns both halves to the terminal defaults.
  write("\33[H\33[1;31;104mA\33[0mB");
  expectColor("basic color", 0, 0, red, brightBlue);
  expectColor("color reset", 0, 1, defaultForeground, black);

  // Index 169 is one point in the xterm color cube. Deliver the RGB background across writes,
  // then reset each half independently.
  write("\33[38;5;169m");
  write("\33[48;2;18;");
  write("52;86mC\33[39mD\33[49mE");
  expectColor("indexed and RGB color", 0, 2, cube, rgb);
  expectColor("default foreground", 0, 3, defaultForeground, rgb);
  expectColor("default background", 0, 4, defaultForeground, black);

  // An invalid component changes nothing, and erasing paints spaces in the active background.
  write("\33[41m\33[38;2;999;1;2m\33[K");
  expectColor("invalid extended color", 0, 5, defaultForeground, red);
  expectColor("colored erase", 0, 7, defaultForeground, red);

  return failures;
}

// Checks manifest authority over each connection returned by the service registry.
static desktop::base::Task testServiceCaller(desktop::base::Executor &executor,
                                             desktop::rpc::TestService::Client &testService,
                                             int turn, int &failures) {
  auto authorityRequest = testService.authorityRequest();
  auto authority = co_await authorityRequest.send();
  if (!authority.ok()) {
    desktop::base::logError("useServices turn %d: authority RPC failed with %ld.", turn,
                            static_cast<long>(authority.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto authorityResults = authority.results();
  constexpr auto kExpectedRights =
      desktop::SystemRights::kTransfer | desktop::SystemRights::kCreateContiguousPageset |
      desktop::SystemRights::kCreateInterrupt | desktop::SystemRights::kGrantIoPorts;
  auto expect = [&](const char *check, int64_t actual, int64_t expected) {
    if (actual != expected) {
      desktop::base::logError("useServices turn %d: %s returned %lld, expected %lld.", turn, check,
                              static_cast<long long>(actual), static_cast<long long>(expected));
      ++failures;
    }
  };
#ifdef __x86_64__
  constexpr auto kExpectedIoPorts = desktop::SystemCallError::kSuccess;
#else
  constexpr auto kExpectedIoPorts = desktop::SystemCallError::kNoCall;
#endif
  expect("System rights", authorityResults.getRights(), static_cast<int64_t>(kExpectedRights));
  expect("contiguous pages", authorityResults.getContiguous(),
         static_cast<int64_t>(desktop::SystemCallError::kSuccess));
  expect("physical pages without permission", authorityResults.getPhysical(),
         static_cast<int64_t>(desktop::SystemCallError::kAccess));
  expect("duplicate without permission", authorityResults.getDuplicate(),
         static_cast<int64_t>(desktop::SystemCallError::kAccess));
  expect("interrupt with invalid flags", authorityResults.getInterruptInvalid(),
         static_cast<int64_t>(desktop::SystemCallError::kInvalid));
  expect("I/O port grant", authorityResults.getIoPorts(), static_cast<int64_t>(kExpectedIoPorts));
  expect("invalid I/O port range", authorityResults.getIoPortsInvalid(),
         static_cast<int64_t>(desktop::SystemCallError::kInvalid));

  executor.stop();
}

// Exercises logging, which is the other half of what a program can say.
//
// What is being shown is that a line goes somewhere different from program output, and that the
// configured level decides which lines go at all. One kept line is enough to exercise delivery;
// emitting pretend warnings, errors and fatal failures on every successful test run only obscures
// real ones.
//
// It is also the one end-to-end exercise of a $oneWay method. Nothing is awaited here: send()
// returns whether the message was written and there is no reply to wait for, which is why this test
// is straight-line code where every other service test is a coroutine.
static int useLogging() {
  desktop::base::logInfo("Logging delivery check.");

  // Exercise an alternate tag without making another default-level line.
  desktop::base::logTagged(desktop::base::LogLevel::kDebug, "SomethingElse",
                           "Alternate logging tag check.");

  int failures = 0;

  // The tag a program logs under is its own name, set from argv[0] before main.
  const auto *tag = desktop::base::logTag();
  debugf("  Lines are tagged \"%s\".\n", tag ? tag : "<none>");
  if (!tag || strcmp(tag, "TestSuite")) {
    debugf("  The tag is not this program's name.\n");
    ++failures;
  }

  // What the Logger keeps is system.log.level, unless the command line asked for something else:
  // the Loader puts what it was booted with in every process's environment. Read here rather than
  // assumed, so that the suite says the same thing under `--command-line "log=debug"` as under a
  // plain boot -- and so that what is checked is that the request arrived, not that a constant is
  // still a constant.
  auto expected = desktop::base::LogLevel::kInfo;
  desktop::base::logWalkSpecification(
      getenv("DESKTOP_LOG"),
      [&](const char *named, size_t length, desktop::base::LogLevel level) {
        if (!named || (tag && (strlen(tag) == length) && !strncmp(named, tag, length))) {
          expected = level;
        }
      },
      [](const char *, size_t) {});

  debugf("  Keeping %s and above.\n", desktop::base::logLevelName(expected));

  for (auto level : {desktop::base::LogLevel::kTrace, desktop::base::LogLevel::kDebug,
                     desktop::base::LogLevel::kInfo, desktop::base::LogLevel::kWarning,
                     desktop::base::LogLevel::kError, desktop::base::LogLevel::kFatal}) {
    if (desktop::base::logEnabled(level) != (level >= expected)) {
      debugf("  %s was %s, and the configuration says otherwise.\n",
             desktop::base::logLevelName(level),
             desktop::base::logEnabled(level) ? "kept" : "dropped");
      ++failures;
    }
  }

  return failures;
}

// The monotonic clock in microseconds, which is what the benchmark measures with and what a trace
// record is stamped with. Two readings of one clock, so the difference means something.
static uint64_t nowMicroseconds() {
  timespec now = {};
  if (clock_gettime(CLOCK_MONOTONIC, &now)) {
    return 0;
  }

  return (static_cast<uint64_t>(now.tv_sec) * 1000000) +
         (static_cast<uint64_t>(now.tv_nsec) / 1000);
}

// How long it takes to start a program, measured the same way every time.
//
// This is the number a change is judged against, so what matters about it is that it is repeatable
// and that it costs nothing to read: it is printed as a line in the log whether or not anything is
// being traced, and `tools/trace-report.py --mode compare` puts two runs side by side. The trace
// says where the time inside a launch went; this says whether it moved.
//
// The first launch is thrown away. It faults in the program and its libraries cold, through a
// compressed volume and a block device, and mixing that into an average is what makes a benchmark
// answer a different question every time depending on what ran before it.
static desktop::base::Task launchBenchmark(desktop::base::Executor &executor,
                                           desktop::rpc::Loader::Client &loader,
                                           uint64_t *durations, int count, int &failures) {
  for (int turn = -1; turn < count; ++turn) {
    auto started = nowMicroseconds();

    auto request = loader.launchRequest();
    request.setName("Hello");

    auto response = co_await request.send();
    if (!response.ok()) {
      debugf("  the benchmark could not launch Hello: %ld.\n",
             static_cast<long>(response.status()));
      ++failures;
      break;
    }

    auto process = response.handles.process;

    // The launch is not finished when the call answers -- the first thread has been started and has
    // not run. Waiting for the process to end is what makes this measure starting a program rather
    // than asking for one to be started.
    if (auto status = co_await desktop::base::Awaitable(executor, process);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  the benchmark could not wait for Hello: %ld.\n", static_cast<long>(status));
      ++failures;
      desktop::base::handleClose(process);
      break;
    }

    desktop::base::handleClose(process);

    if (turn >= 0) {
      durations[turn] = nowMicroseconds() - started;
    }
  }

  // run() blocks in portWait until something says otherwise, so a coroutine that merely finishes
  // leaves the loop waiting for a packet nothing is going to send.
  executor.stop();
}

static int benchmarkLaunch() {
  constexpr int kRuns = 10;

  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  the benchmark could not reach the Loader: %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    debugf("  the benchmark has no executor.\n");
    desktop::base::handleClose(channel);
    return 1;
  }

  int failures = 0;
  uint64_t durations[kRuns] = {};

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);

  transport.start();
  executor.spawn(launchBenchmark(executor, loader, durations, kRuns, failures));
  executor.run();
  transport.stop();
  desktop::base::handleClose(channel);

  if (failures) {
    return failures;
  }

  // Sorted for the median. Ten elements, so the insertion sort is the whole of it.
  for (int i = 1; i < kRuns; ++i) {
    auto held = durations[i];
    int j = i - 1;
    while ((j >= 0) && (durations[j] > held)) {
      durations[j + 1] = durations[j];
      --j;
    }

    durations[j + 1] = held;
  }

  uint64_t total = 0;
  for (auto each : durations) {
    total += each;
  }

  // logInfo rather than debugf, because this is the one line of the benchmark that has to reach the
  // captured console whatever the log level is.
  desktop::base::logInfo(
      "Launch benchmark: %d runs, min %llu us, median %llu us, max %llu us, mean %llu us.", kRuns,
      static_cast<unsigned long long>(durations[0]),
      static_cast<unsigned long long>(durations[kRuns / 2]),
      static_cast<unsigned long long>(durations[kRuns - 1]),
      static_cast<unsigned long long>(total / kRuns));

  // And into the trace, so that a run captured with --trace carries the headline number beside the
  // breakdown of it rather than only in a log line somebody has to find.
  desktop::base::traceCounter(desktop::TraceCategory::kApp, "launchMedianMicroseconds",
                              durations[kRuns / 2]);
  desktop::base::traceFlush();

  return 0;
}

// Exercises tracing: the category filter, the record buffer, and the shape a flush puts on the
// debug port.
//
// What this cannot check is that the bytes decode: the reader is tools/trace-report.py on the build
// machine, and nothing in the guest can tell a record that was written wrongly from one that was
// read wrongly. So this emits a pattern the host test also constructs by hand -- a span with two
// nested children and a known amount of time unaccounted for between them -- and the two meet in
// tools/trace_report_test.py.
static int useTracing() {
  int failures = 0;

  // The names DESKTOP_TRACE is written in, which is the only place they are parsed.
  if (desktop::base::traceParseCategories("loader,rpc") !=
      (desktop::traceCategoryBit(desktop::TraceCategory::kLoader) |
       desktop::traceCategoryBit(desktop::TraceCategory::kRpc))) {
    debugf("  Two category names did not parse to two bits.\n");
    ++failures;
  }

  if (desktop::base::traceParseCategories("all") != desktop::kTraceAllCategories) {
    debugf("  \"all\" did not parse to every category.\n");
    ++failures;
  }

  // An unrecognised name is ignored rather than refused, so that a category added later does not
  // stop an older program from starting.
  if (desktop::base::traceParseCategories("rpc,nonsense") !=
      desktop::traceCategoryBit(desktop::TraceCategory::kRpc)) {
    debugf("  An unknown category name was not ignored.\n");
    ++failures;
  }

  if (desktop::base::traceParseCategories("") || desktop::base::traceParseCategories("none")) {
    debugf("  An empty request enabled something.\n");
    ++failures;
  }

  auto before = desktop::base::traceCategories();
  desktop::base::traceSetCategories(desktop::traceCategoryBit(desktop::TraceCategory::kApp));

  if (!desktop::base::traceEnabled(desktop::TraceCategory::kApp) ||
      desktop::base::traceEnabled(desktop::TraceCategory::kRpc)) {
    debugf("  Setting one category did not enable exactly that one.\n");
    ++failures;
  }

  // The pattern. Nested spans, a counter, an instant and both ends of a flow, so that every kind
  // the host decodes appears at least once in a real trace.
  {
    DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "testTrace");

    {
      DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "testTraceFirst");
      desktop::base::traceInstant(desktop::TraceCategory::kApp, "testTraceMoment");
    }

    {
      DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kApp, "testTraceSecond");
      desktop::base::traceCounter(desktop::TraceCategory::kApp, "testTraceCount", 7);
    }

    auto flow = desktop::base::traceFlowOut(desktop::TraceCategory::kApp, "testTraceFlow");
    if (!flow) {
      debugf("  An enabled category minted no flow identity.\n");
      ++failures;
    }

    desktop::base::traceFlowIn(desktop::TraceCategory::kApp, "testTraceFlow", flow);
  }

  desktop::base::traceFlush();

  // Off again, so that the rest of the suite is not traced and the console carries only the block
  // this case meant to put there.
  desktop::base::traceSetCategories(before);

  if (desktop::base::traceEnabled(desktop::TraceCategory::kApp) && !before) {
    debugf("  Tracing stayed on after it was turned off.\n");
    ++failures;
  }

  // A disabled category costs a branch and records nothing. Nothing here can observe the absence
  // directly, so what is checked is that the calls are safe to make.
  desktop::base::traceInstant(desktop::TraceCategory::kBlock, "testTraceDisabled");
  desktop::base::traceFlush();

  return failures;
}

// Exercises the kernel's half of tracing: the mask, the buffers it allocates on first use, and the
// flush that is the only thing that drains them.
//
// What it cannot check is the content, for the same reason the case above cannot: the reader is on
// the build machine. What a run with -Dtrace_categories=sched checks instead is that the report's
// per-process time on a processor agrees with what the statistics service says about the same
// interval -- two independent accounts of one number, which is worth having permanently.
static int useKernelTracing() {
  int failures = 0;

  uint64_t previous = ~uint64_t{0};
  if (desktop::base::traceControl(desktop::traceCategoryBit(desktop::TraceCategory::kSched),
                                  &previous) != desktop::SystemCallError::kSuccess) {
    debugf("  The kernel would not take a trace mask.\n");
    ++failures;
  }

  // Answering with what was in force is what lets a caller scope tracing to what it is measuring
  // and put back whatever it found.
  if (previous == ~uint64_t{0}) {
    debugf("  traceControl did not answer with the previous mask.\n");
    ++failures;
  }

  // Something for the scheduler to record. A sleep gives the processor up, which is the switch the
  // record is about.
  for (int turn = 0; turn < 4; ++turn) {
    timespec pause = {0, 2000000};
    nanosleep(&pause, nullptr);
  }

  uint64_t restored = 0;
  if (desktop::base::traceControl(previous, &restored) != desktop::SystemCallError::kSuccess) {
    debugf("  The kernel would not take the mask back.\n");
    ++failures;
  }

  if (restored != desktop::traceCategoryBit(desktop::TraceCategory::kSched)) {
    debugf("  The mask that came back was not the one that was set.\n");
    ++failures;
  }

  // Nothing on a kernel trace path flushes, so this is the only thing that empties the buffers.
  if (desktop::base::traceFlushKernel() != desktop::SystemCallError::kSuccess) {
    debugf("  The kernel would not flush its buffers.\n");
    ++failures;
  }

  return failures;
}

// Exercises a service that nothing had started: declared in a manifest, found by name, and built
// because somebody asked for it.
//
// Twice, and the second time is the point. A service is one process however many callers it has, so
// the second open must join the one already running rather than start another -- which the Loader's
// log says outright, and which is the difference between a service registry and a launcher.
static int useServices() {
  debugf("Opening a service nothing had started:\n");

  int failures = 0;
  for (int turn = 1; turn <= 2; ++turn) {
    desktop::ChannelHandle channel;
    if (auto status = openService("testservice", channel);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  turn %d: opening \"testservice\" failed with %ld.\n", turn,
             static_cast<long>(status));
      return failures + 1;
    }

    debugf("  turn %d: opened \"testservice\" and got channel %llu.\n", turn,
           static_cast<unsigned long long>(static_cast<uint64_t>(channel)));

    desktop::base::Executor executor;
    if (!executor.valid()) {
      return failures + 1;
    }

    desktop::base::rpc::Client transport(executor, channel,
                                         desktop::rpc::TestService::kInterfaceId);
    desktop::rpc::TestService::Client testService(transport);

    transport.start();
    executor.spawn(testServiceCaller(executor, testService, turn, failures));
    executor.run();

    desktop::base::handleClose(channel);
  }

  // A name no manifest declares. The service registry has to answer rather than stop, and has to
  // say that it does not know the name rather than starting something and failing later.
  desktop::ChannelHandle nothing;
  auto status = openService("nothing", nothing);
  debugf("  opening a name nothing declares answered %ld.\n", static_cast<long>(status));

  if (status == desktop::SystemCallError::kSuccess) {
    debugf("  it should not have succeeded.\n");
    ++failures;
  }

  return failures;
}

// Asks the Device Manager what bound.
//
// Opening "devices" is what starts the manager, which reads the device table, matches it against
// what the driver manifests declare, and hands each device to the driver that claims it -- so by
// the time this call is answered the machine has been enumerated and bound. That ordering is not
// incidental: the manager finishes binding before it answers its first caller, precisely so that
// the first list() sees a finished machine rather than one halfway through.
static desktop::base::Task deviceRegistryCaller(desktop::base::Executor &executor,
                                                desktop::rpc::DeviceRegistry::Client &devices,
                                                int &failures) {
  auto listRequest = devices.listRequest();
  listRequest.setClass("");

  auto listed = co_await listRequest.send();
  if (!listed.ok()) {
    debugf("  listing devices failed with %ld.\n", static_cast<long>(listed.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto names = listed.results().getDevices();
  printf("Device manager bound %u device(s):\n", names.size());
  for (auto name : names) {
    printf("  %s\n", name.cStr());
  }

  // Every machine this runs on has something a driver takes. Nothing here says how many, because
  // that is a property of the board and not of the model.
  if (!names.size()) {
    debugf("  nothing bound, and both machines have something that should.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  // And a bound device can be reached by the name it was given, which goes all the way through:
  // the manager tells the driver about the caller, the driver takes the channel, and what comes
  // back is one end of a conversation with a device.
  auto openRequest = devices.openRequest();
  openRequest.setName(names[0]);

  auto opened = co_await openRequest.send();
  if (!opened.ok()) {
    debugf("  opening %s failed with %ld.\n", names[0].cStr(), static_cast<long>(opened.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  debugf("  opened %s and got channel %llu.\n", names[0].cStr(),
         static_cast<unsigned long long>(static_cast<uint64_t>(opened.handles.device)));
  desktop::base::handleClose(opened.handles.device);

  // The entropy class, which is the first one a real driver serves. A machine with no such device
  // is not a failure -- the PC has no virtio-mmio at all until PCI arrives -- so this asks and goes
  // on if the answer is nothing.
  //
  // Everything below awaits in this coroutine rather than spawning tasks and running the executor
  // again. A nested run() works until the first thing after it suspends: stop() clears the flag the
  // outer loop is running on, so that loop exits and everything past that point is skipped without
  // ever failing.
  auto entropyRequest = devices.listRequest();
  entropyRequest.setClass("entropy");

  auto entropyList = co_await entropyRequest.send();
  if (entropyList.ok() && entropyList.results().getDevices().size()) {
    auto name = entropyList.results().getDevices()[0];
    auto openEntropy = devices.openRequest();
    openEntropy.setName(name);

    auto entropyDevice = co_await openEntropy.send();
    if (!entropyDevice.ok()) {
      debugf("  opening %s failed with %ld.\n", name.cStr(),
             static_cast<long>(entropyDevice.status()));
      ++failures;
    } else {
      desktop::base::rpc::Client entropyTransport(executor, entropyDevice.handles.device,
                                                  desktop::rpc::Entropy::kInterfaceId);
      desktop::rpc::Entropy::Client entropy(entropyTransport);
      entropyTransport.start();

      // Twice, and both are printed. What this proves is the whole of the driver: it mapped a
      // device's registers uncached, negotiated with it, put a buffer in a queue the device reads
      // by physical address, waited on a real interrupt, and came back with what the device wrote.
      // Two reads that came back identical would mean it was reading its own zeroed buffer.
      unsigned char taken[2][16] = {};
      for (auto &into : taken) {
        auto request = entropy.readRequest();
        request.setCount(sizeof(into));

        auto answer = co_await request.send();
        if (!answer.ok() || (answer.results().getData().size() != sizeof(into))) {
          debugf("  reading entropy failed with %ld.\n", static_cast<long>(answer.status()));
          ++failures;
          break;
        }

        memcpy(into, answer.results().getData().begin(), sizeof(into));
      }

      debugf("  %s supplied two entropy samples.\n", name.cStr());
      if (!memcmp(taken[0], taken[1], sizeof(taken[0]))) {
        debugf("  two reads of an entropy device came back the same.\n");
        ++failures;
      }

      entropyTransport.stop();
      desktop::base::handleClose(entropyDevice.handles.device);
    }
  }

  // One keyboard, whichever of the three the device set put there: virtio over the machine's own
  // transport, USB on the xHCI, or the PC's PS/2 controller. Opening it is enough here: a read
  // quite correctly waits for a person, which an automatic test must not.
  auto keyboardRequest = devices.listRequest();
  keyboardRequest.setClass("keyboard");
  auto keyboardList = co_await keyboardRequest.send();
  if (!keyboardList.ok() || (keyboardList.results().getDevices().size() != 1)) {
    debugf("  expected one keyboard, listing answered %ld with %u.\n",
           static_cast<long>(keyboardList.status()),
           keyboardList.ok() ? keyboardList.results().getDevices().size() : 0);
    ++failures;
  } else {
    auto name = keyboardList.results().getDevices()[0];
    auto openKeyboard = devices.openRequest();
    openKeyboard.setName(name);
    auto keyboard = co_await openKeyboard.send();
    if (!keyboard.ok()) {
      debugf("  opening %s failed with %ld.\n", name.cStr(), static_cast<long>(keyboard.status()));
      ++failures;
    } else {
      desktop::base::handleClose(keyboard.handles.device);
    }
  }

  // The block class: every disk the bus enumerated can be opened and asked about itself. What is
  // on them is not read here -- the volumes mounted off them are, by the file system tests below,
  // which is where a driver that reads the wrong block shows up as a file that does not match.
  auto blockRequest = devices.listRequest();
  blockRequest.setClass("block");

  auto blockList = co_await blockRequest.send();
  if (blockList.ok() && blockList.results().getDevices().size()) {
    for (auto name : blockList.results().getDevices()) {
      auto openBlock = devices.openRequest();
      openBlock.setName(name);

      auto blockDevice = co_await openBlock.send();
      if (!blockDevice.ok()) {
        debugf("  opening %s failed with %ld.\n", name.cStr(),
               static_cast<long>(blockDevice.status()));
        ++failures;
        continue;
      }

      desktop::base::rpc::Client blockTransport(executor, blockDevice.handles.device,
                                                desktop::rpc::Block::kInterfaceId);
      desktop::rpc::Block::Client disk(blockTransport);
      blockTransport.start();

      auto described = co_await disk.infoRequest().send();
      if (!described.ok()) {
        debugf("  asking %s about itself failed with %ld.\n", name.cStr(),
               static_cast<long>(described.status()));
        ++failures;
        blockTransport.stop();
        desktop::base::handleClose(blockDevice.handles.device);
        continue;
      }

      printf("  %s: %llu blocks of %u bytes%s.\n", name.cStr(),
             static_cast<unsigned long long>(described.results().getBlockCount()),
             described.results().getBlockSize(),
             described.results().getReadOnly() ? ", read only" : "");

      blockTransport.stop();
      desktop::base::handleClose(blockDevice.handles.device);
    }
  }

  // A name no device answers to is refused rather than answered with something.
  auto missingRequest = devices.openRequest();
  missingRequest.setName("nothing/0");

  auto missing = co_await missingRequest.send();
  debugf("  opening a device name nothing answers to said %ld.\n",
         static_cast<long>(missing.status()));
  if (missing.ok()) {
    ++failures;
  }

  executor.stop();
  co_return;
}

static int useDevices() {
  debugf("Asking what the device manager bound:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("devices", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"devices\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel,
                                       desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client devices(transport);

  transport.start();
  executor.spawn(deviceRegistryCaller(executor, devices, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

// Opens one device by name out of the registry, so that a caller of a device class has a step it
// can take before it starts speaking that class's interface.
static desktop::base::Task openDevice(desktop::base::Executor &executor,
                                      desktop::rpc::DeviceRegistry::Client &devices,
                                      const char *name, desktop::ChannelHandle &channel,
                                      int &failures) {
  auto request = devices.openRequest();
  request.setName(name);

  auto opened = co_await request.send();
  if (!opened.ok()) {
    debugf("  opening %s failed with %ld.\n", name, static_cast<long>(opened.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  channel = opened.handles.device;
  executor.stop();
}

static int firmwareFramebufferPixels() {
  int failures = 0;
  auto expect = [&](bool ok, const char *what) {
    if (!ok) {
      desktop::base::logError("Firmware framebuffer: %s", what);
      ++failures;
    }
  };
  desktop::FramebufferLayout layout{3, 2, 16, 4, 0xff0000, 0xff00, 0xff, 0xff000000};
  expect(layout.valid(32), "padded XRGB layout rejected");
  expect(!layout.valid(31), "truncated aperture accepted");
  auto invalid = layout;
  invalid.stride = 11;
  expect(!invalid.valid(32), "short row accepted");
  invalid = layout;
  invalid.redMask = 0xff00;
  expect(!invalid.valid(32), "overlapping channels accepted");
  invalid = layout;
  invalid.redMask = 0x550000;
  expect(!invalid.valid(32), "noncontiguous channel accepted");
  invalid = layout;
  invalid.width = UINT32_MAX;
  expect(!invalid.valid(UINT64_MAX), "overflowing source stride accepted");
  invalid = layout;
  invalid.bytesPerPixel = 5;
  expect(!invalid.valid(UINT64_MAX), "oversized pixel accepted");
  invalid = layout;
  invalid.redMask = 0;
  expect(!invalid.valid(32), "missing channel accepted");

  alignas(4) uint8_t output[40];
  uint32_t source[] = {0xff112233, 0xffabcdef, 0xff010203, 0xff445566, 0xff778899, 0xffaabbcc};
  memset(output, 0xa5, sizeof(output));
  desktop::firmwarefb::copy(layout, output + 4, source, 1, 1, UINT32_MAX, UINT32_MAX);
  for (size_t i = 0; i < sizeof(output); ++i) {
    const uint8_t expected[] = {0x99, 0x88, 0x77, 0, 0xcc, 0xbb, 0xaa, 0};
    expect(output[i] == (i >= 24 && i < 32 ? expected[i - 24] : 0xa5),
           "clipped copy touched padding, guards, or wrong pixels");
  }
  auto unchanged = [&] {
    uint8_t before[40];
    memcpy(before, output, sizeof(output));
    desktop::firmwarefb::copy(layout, output + 4, source, UINT32_MAX, 0, 1, 1);
    desktop::firmwarefb::copy(layout, output + 4, source, 0, UINT32_MAX, 1, 1);
    desktop::firmwarefb::copy(layout, output + 4, source, 0, 0, 0, 2);
    expect(memcmp(before, output, sizeof(output)) == 0, "empty copy wrote pixels");
  };
  unchanged();
  layout = {1, 1, 4, 4, 0xff, 0xff00, 0xff0000, 0xff000000};
  desktop::firmwarefb::copy(layout, output + 1, source, 0, 0, 1, 1);
  expect(output[1] == 0x11 && output[2] == 0x22 && output[3] == 0x33 && output[4] == 0,
         "RGBX conversion or unaligned aperture failed");
  layout = {1, 1, 3, 3, 0xff0000, 0xff00, 0xff, 0};
  expect(layout.valid(3), "24-bit layout rejected");
  desktop::firmwarefb::copy(layout, output, source, 0, 0, 1, 1);
  expect(output[0] == 0x33 && output[1] == 0x22 && output[2] == 0x11, "24-bit conversion failed");
  layout = {3, 1, 8, 2, 0xf800, 0x7e0, 0x1f, 0};
  expect(layout.valid(8), "RGB565 layout rejected");
  const uint32_t primaries[] = {0xff0000, 0x00ff00, 0x0000ff};
  desktop::firmwarefb::copy(layout, output, primaries, 0, 0, 3, 1);
  const uint8_t rgb565[] = {0, 0xf8, 0xe0, 7, 0x1f, 0};
  expect(memcmp(output, rgb565, sizeof(rgb565)) == 0, "RGB565 conversion failed");
  layout = {1, 1, 4, 4, 0x3ff00000, 0xffc00, 0x3ff, 0xc0000000};
  const uint32_t white[] = {0xffffff};
  desktop::firmwarefb::copy(layout, output, white, 0, 0, 1, 1);
  const uint8_t rgb10[] = {0xff, 0xff, 0xff, 0x3f};
  expect(memcmp(output, rgb10, sizeof(rgb10)) == 0, "10-bit scaling failed");
  return failures;
}

// Exercise the selected display through the same shared-memory contract as the compositor.
static desktop::base::Task displayCaller(desktop::base::Executor &executor,
                                         desktop::rpc::Display::Client &display, int &failures,
                                         bool firmware) {
  auto mode = co_await display.modeRequest().send();
  if (!mode.ok()) {
    debugf("  asking for the mode failed with %ld.\n", static_cast<long>(mode.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto width = mode.results().getWidth();
  auto height = mode.results().getHeight();
  auto stride = mode.results().getStride();
  auto generation = mode.results().getGeneration();
  printf("Display: %ux%u, %u bytes to a row.\n", width, height, stride);

  if (!width || !height || (stride < width * 4)) {
    debugf("  a mode with no pixels, or rows too short to hold them.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  if (firmware) {
    auto tablePages = desktop::base::PagesetRef::deviceTable();
    auto mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, tablePages.size());
    auto address = mapping.map(tablePages, tablePages.size(), desktop::MemoryPermissions::kRead,
                               desktop::MemoryCache::kWriteBack, 0, mapping.start());
    desktop::DeviceTable table(reinterpret_cast<const void *>(address), tablePages.size());
    desktop::DeviceTable::Node scanout;
    if (!table.find("firmware:framebuffer", scanout) || scanout.registerCount != 1 ||
        !scanout.framebuffer.valid(scanout.registers[0].size) ||
        width != scanout.framebuffer.width || height != scanout.framebuffer.height) {
      desktop::base::logError("Display mode does not match the firmware handoff.");
      ++failures;
    }
  } else if ((width != DESKTOP_DISPLAY_WIDTH) || (height != DESKTOP_DISPLAY_HEIGHT)) {
    desktop::base::logError("Display mode differs from the configured QEMU virtio mode.");
    ++failures;
  }

  // Both drivers expose packed XRGB RAM regardless of scanout padding or pixel format.
  if (stride != width * 4) {
    debugf("  a stride of %u for a width of %u, which is not how a resource is packed.\n", stride,
           width);
    ++failures;
  }

  if (!generation) {
    debugf("  a mode nobody has ever set, which is a display showing nothing.\n");
    ++failures;
  }

  auto frame = co_await display.frameRequest().send();
  if (!frame.ok()) {
    debugf("  asking for the framebuffer failed with %ld.\n", static_cast<long>(frame.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto extent = static_cast<size_t>(frame.results().getSize());
  if (extent < static_cast<size_t>(stride) * height) {
    debugf("  the framebuffer is %llu bytes, which is less than the mode needs.\n",
           static_cast<unsigned long long>(extent));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Pageset pixels(desktop::base::PagesetRef(frame.handles.pages, extent));
  auto reservation = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  auto *base = reinterpret_cast<uint8_t *>(
      reservation.map(pixels, extent, desktop::MemoryPermissions::kReadWrite,
                      desktop::MemoryCache::kWriteBack, 0, reservation.start()));

  // Four quadrants of flat color, which is a picture that is obviously right or obviously wrong
  // from across a room -- and which no amount of getting the stride wrong produces by accident.
  constexpr uint32_t kColors[] = {0x00c04040, 0x0040c040, 0x004040c0, 0x00c0c040};
  for (uint32_t y = 0; y < height; ++y) {
    auto *row = reinterpret_cast<uint32_t *>(base + static_cast<size_t>(y) * stride);
    for (uint32_t x = 0; x < width; ++x) {
      row[x] = kColors[((y >= height / 2) ? 2 : 0) + ((x >= width / 2) ? 1 : 0)];
    }
  }

  auto shown = co_await [&] {
    auto request = display.flushRequest();
    request.setX(0);
    request.setY(0);
    request.setWidth(width);
    request.setHeight(height);
    return request.send();
  }();

  if (!shown.ok()) {
    debugf("  flushing the whole screen failed with %ld.\n", static_cast<long>(shown.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  debugf("  painted %ux%u and put it on the screen.\n", width, height);

  // A rectangle outside the mode, which is clipped rather than refused: a caller that rounded one
  // outward should not have to have got the arithmetic exactly right.
  auto clipped = co_await [&] {
    auto request = display.flushRequest();
    request.setX(width - 8);
    request.setY(height - 8);
    request.setWidth(4096);
    request.setHeight(4096);
    return request.send();
  }();

  if (!clipped.ok()) {
    debugf("  a rectangle past the edge was refused with %ld, and should have been clipped.\n",
           static_cast<long>(clipped.status()));
    ++failures;
  }

  // Watching for a mode that is not the one this already knows about. A caller that is behind is
  // answered at once, which is what keeps a console from hanging on a change it has already been
  // told about through some other route.
  auto behind = co_await [&] {
    auto request = display.watchRequest();
    request.setSince(generation - 1);
    return request.send();
  }();

  if (!behind.ok()) {
    debugf("  watching from an older generation failed with %ld.\n",
           static_cast<long>(behind.status()));
    ++failures;
  } else if (behind.results().getGeneration() != generation) {
    debugf("  watching answered with generation %u rather than %u.\n",
           behind.results().getGeneration(), generation);
    ++failures;
  }

  // And one that is not behind, which stays pending. Nothing here resizes a window, so the only
  // thing to check is that it is still waiting after another round trip has been there and back --
  // and that leaving it pending costs the display nothing, because the transport is closed on the
  // way out of useDisplay and the driver keeps the context until it is.
  auto current = [&] {
    auto request = display.watchRequest();
    request.setSince(generation);
    return request.send();
  }();

  auto meanwhile = co_await display.modeRequest().send();
  if (!meanwhile.ok()) {
    debugf("  asking for the mode behind a pending watch failed with %ld.\n",
           static_cast<long>(meanwhile.status()));
    ++failures;
  }

  if (current.await_ready()) {
    debugf("  watching from the current generation answered, and there has been no new mode.\n");
    ++failures;
  }

  executor.stop();
}

// Opens the display the Device Manager bound and draws on it.
// The window system, from the protocol upwards. See services/windows.md.
//
// Opening "windows" is what starts the compositor, and starting it is what makes it take the
// display and lay out whatever is already there -- so the first configure sees a finished answer.
static desktop::base::Task windowCaller(desktop::base::Executor &executor,
                                        desktop::rpc::Compositor::Client &compositor,
                                        uint32_t displayWidth, uint32_t displayHeight,
                                        int &failures) {
  auto made = co_await [&] {
    auto request = compositor.createWindowRequest();
    request.setTitle("Test");
    return request.send();
  }();

  if (!made.ok()) {
    debugf("  making a window failed with %ld.\n", static_cast<long>(made.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Channel window(desktop::base::ChannelRef(made.handles.window));
  desktop::base::rpc::Client transport(executor, window.handle(),
                                       desktop::rpc::Window::kInterfaceId);
  desktop::rpc::Window::Client client(transport);
  transport.start();

  // Generation zero is what nothing has been told yet, so asking about it is asking for whatever
  // there is. A window that has been placed is on a later one, so this is answered rather than
  // left pending.
  auto configured = co_await [&] {
    auto request = client.configureRequest();
    request.setSince(0);
    return request.send();
  }();

  if (!configured.ok()) {
    debugf("  asking what to be failed with %ld.\n", static_cast<long>(configured.status()));
    ++failures;
    transport.stop();
    executor.stop();
    co_return;
  }

  auto width = configured.results().getWidth();
  auto height = configured.results().getHeight();
  auto scale = configured.results().getScale();
  auto generation = configured.results().getGeneration();

  // The compositor takes its scale from system.display.scale, so the settings say what a window
  // should have been given. Read the same way the compositor reads it, which is what makes this a
  // check on the compositor rather than a second copy of the number.
  {
    desktop::settings::Diagnostic error;
    auto display = desktop::settings::domain::open({}, "system.display", error);
    const auto *wanted = display ? display->get("scale") : nullptr;
    if (wanted == nullptr || !wanted->isNumber()) {
      desktop::base::logError("  the display settings say no scale: %s", error.format().c_str());
      ++failures;
    } else if (auto expected = static_cast<uint32_t>(std::lround(wanted->asNumber() * 120.0));
               scale != expected) {
      desktop::base::logError("  a scale of %u where system.display.scale asks for %u.", scale,
                              expected);
      ++failures;
    }
  }

  if (!generation) {
    debugf("  a configuration nobody has ever made, which is a window nothing placed.\n");
    ++failures;
  }

  auto pixelWidth = desktop::window::pixelsFor(width, scale);
  auto pixelHeight = desktop::window::pixelsFor(height, scale);

  // How much of the screen a window gets is the compositor's tiling and depends on what else is
  // open -- the Console has a window of its own. What holds whatever else is there is that this is
  // a real tile of the screen: the frame around it fits on the display and is no smaller than a
  // frame may be dragged to.
  desktop::compositor::Frame frame(scale);
  auto around =
      frame.around({frame.border(), frame.border() + frame.caption(), pixelWidth, pixelHeight});

  if (around.empty() || around.width > displayWidth || around.height > displayHeight ||
      around.width < frame.minimumWidth() || around.height < frame.minimumHeight()) {
    desktop::base::logError("A %ux%u window is not a tile of a %ux%u screen at %u/120.", width,
                            height, displayWidth, displayHeight, scale);
    ++failures;
  }

  // A buffer of no size is not a buffer.
  auto refused = co_await [&] {
    auto request = client.acquireRequest();
    request.setWidth(0);
    request.setHeight(pixelHeight);
    return request.send();
  }();

  if (refused.ok() || refused.status() != desktop::SystemCallError::kInvalid) {
    debugf("  a buffer of no width was not refused.\n");
    ++failures;
  }

  auto take = [&](uint32_t wide, uint32_t high) {
    auto request = client.acquireRequest();
    request.setWidth(wide);
    request.setHeight(high);
    return request.send();
  };

  auto first = co_await take(pixelWidth, pixelHeight);
  if (!first.ok()) {
    debugf("  acquiring a %ux%u buffer failed with %ld.\n", pixelWidth, pixelHeight,
           static_cast<long>(first.status()));
    ++failures;
    transport.stop();
    executor.stop();
    co_return;
  }

  auto stride = first.results().getStride();
  auto extent = static_cast<size_t>(first.results().getSize());
  auto firstBuffer = first.results().getBuffer();

  if (stride < pixelWidth * 4 || extent < static_cast<size_t>(stride) * pixelHeight) {
    debugf("  a %u byte stride and %llu bytes for %ux%u, which does not hold it.\n", stride,
           static_cast<unsigned long long>(extent), pixelWidth, pixelHeight);
    ++failures;
    transport.stop();
    executor.stop();
    co_return;
  }

  desktop::base::Pageset pages(desktop::base::PagesetRef(first.handles.pages, extent));
  auto reservation = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  auto *base = reinterpret_cast<uint8_t *>(
      reservation.map(pages, extent, desktop::MemoryPermissions::kReadWrite,
                      desktop::MemoryCache::kWriteBack, 0, reservation.start()));

  // Four quadrants again, for the reason useDisplay paints them: a picture that is obviously right
  // or obviously wrong from across a room, and one no amount of getting the stride wrong produces.
  constexpr uint32_t kColors[] = {0x0040c0c0, 0x00c040c0, 0x00c0c040, 0x00404040};
  for (uint32_t y = 0; y < pixelHeight; ++y) {
    auto *row = reinterpret_cast<uint32_t *>(base + static_cast<size_t>(y) * stride);
    for (uint32_t x = 0; x < pixelWidth; ++x) {
      row[x] = kColors[((y >= pixelHeight / 2) ? 2 : 0) + ((x >= pixelWidth / 2) ? 1 : 0)];
    }
  }

  auto show = [&](uint32_t buffer, uint32_t x, uint32_t y, uint32_t wide, uint32_t high) {
    auto request = client.commitRequest();
    request.setBuffer(buffer);
    request.setScale(scale);
    request.setGeneration(generation);
    auto damage = request.initDamage(1);
    damage[0].setX(x);
    damage[0].setY(y);
    damage[0].setWidth(wide);
    damage[0].setHeight(high);
    return request.send();
  };

  {
    auto request = client.commitRequest();
    request.setBuffer(firstBuffer);
    request.setScale(scale);
    request.setGeneration(generation - 1);
    auto stale = co_await request.send();
    if (stale.ok() || stale.status() != desktop::SystemCallError::kInvalid) {
      desktop::base::logError("A stale window frame was not rejected.");
      ++failures;
    }
  }

  auto shown = co_await show(firstBuffer, 0, 0, pixelWidth, pixelHeight);
  if (!shown.ok()) {
    debugf("  showing the first frame failed with %ld.\n", static_cast<long>(shown.status()));
    ++failures;
    transport.stop();
    executor.stop();
    co_return;
  }

  // Nothing to release: a first frame replaces nothing.
  if (shown.results().getReleased().size() != 0) {
    debugf("  a first frame released %u buffer(s), and it replaced none.\n",
           shown.results().getReleased().size());
    ++failures;
  }

  debugf("  painted %ux%u logical at %u/120 and put it on the screen.\n", width, height, scale);

  // A second buffer, and the frame that replaces the first with it. Committing this is what makes
  // the first one the client's to draw into again, which is the whole of double buffering.
  auto second = co_await take(pixelWidth, pixelHeight);
  if (!second.ok()) {
    debugf("  acquiring a second buffer failed with %ld.\n", static_cast<long>(second.status()));
    ++failures;
    transport.stop();
    executor.stop();
    co_return;
  }

  auto secondBuffer = second.results().getBuffer();
  desktop::base::Pageset secondPages(desktop::base::PagesetRef(second.handles.pages, extent));
  auto secondReservation = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  auto *secondBase = reinterpret_cast<uint8_t *>(
      secondReservation.map(secondPages, extent, desktop::MemoryPermissions::kReadWrite,
                            desktop::MemoryCache::kWriteBack, 0, secondReservation.start()));

  for (uint32_t y = 0; y < pixelHeight; ++y) {
    auto *row = reinterpret_cast<uint32_t *>(secondBase + static_cast<size_t>(y) * stride);
    for (uint32_t x = 0; x < pixelWidth; ++x) {
      row[x] =
          kColors[((y >= pixelHeight / 2) ? 2 : 0) + ((x >= pixelWidth / 2) ? 1 : 0)] ^ 0x00202020;
    }
  }

  auto swapped = co_await show(secondBuffer, 0, 0, pixelWidth, pixelHeight);
  if (!swapped.ok()) {
    debugf("  showing the second frame failed with %ld.\n", static_cast<long>(swapped.status()));
    ++failures;
  } else {
    auto released = swapped.results().getReleased();
    if (released.size() != 1 || released[0] != firstBuffer) {
      debugf("  a frame that replaced buffer %u released %u buffer(s).\n", firstBuffer,
             released.size());
      ++failures;
    }
  }

  // The buffer on the screen cannot be taken back, because what would replace it is nothing.
  auto held = co_await [&] {
    auto request = client.releaseRequest();
    request.setBuffer(secondBuffer);
    return request.send();
  }();

  if (held.ok() || held.status() != desktop::SystemCallError::kNotReady) {
    debugf("  the buffer on the screen was given up.\n");
    ++failures;
  }

  // The one it replaced can.
  auto gone = co_await [&] {
    auto request = client.releaseRequest();
    request.setBuffer(firstBuffer);
    return request.send();
  }();

  if (!gone.ok()) {
    debugf("  releasing a buffer nothing shows failed with %ld.\n",
           static_cast<long>(gone.status()));
    ++failures;
  }

  // And a buffer this window never had is not one to show or to give back.
  auto stranger = co_await show(firstBuffer, 0, 0, 1, 1);
  if (stranger.ok() || stranger.status() != desktop::SystemCallError::kNotFound) {
    debugf("  committing a buffer that was released was not refused.\n");
    ++failures;
  }

  // Raw protocol clients can recommit the displayed buffer; this releases nothing.
  auto again = co_await show(secondBuffer, 0, 0, 8, 8);
  if (!again.ok()) {
    debugf("  redrawing into the buffer on the screen failed with %ld.\n",
           static_cast<long>(again.status()));
    ++failures;
  } else if (again.results().getReleased().size() != 0) {
    debugf("  redrawing into the buffer on the screen released one.\n");
    ++failures;
  }

  transport.stop();
  executor.stop();
}

// Makes a window and stops the executor, which is how a caller that is not a coroutine gets one.
static desktop::base::Task makeWindow(desktop::base::Executor &executor,
                                      desktop::rpc::Compositor::Client &compositor,
                                      const char *title, desktop::ChannelHandle &found,
                                      int &failures) {
  auto request = compositor.createWindowRequest();
  request.setTitle(title);

  auto made = co_await request.send();
  if (made.ok()) {
    found = made.handles.window;
  } else {
    debugf("  making a window failed with %ld.\n", static_cast<long>(made.status()));
    ++failures;
  }

  executor.stop();
}

// Asks a window what to be, and stops the executor.
static desktop::base::Task askConfiguration(desktop::base::Executor &executor,
                                            desktop::rpc::Window::Client &client, uint32_t since,
                                            uint32_t &generation, int &failures) {
  auto request = client.configureRequest();
  request.setSince(since);

  auto answered = co_await request.send();
  if (answered.ok()) {
    generation = answered.results().getGeneration();
  } else {
    debugf("  asking what to be failed with %ld.\n", static_cast<long>(answered.status()));
    ++failures;
  }

  executor.stop();
}

// Left outstanding on purpose: a configure for the generation a window is already on has nothing
// to answer with until something changes.
static desktop::base::Task watchConfiguration(desktop::rpc::Window::Client &client, uint32_t since,
                                              bool &answered) {
  auto request = client.configureRequest();
  request.setSince(since);
  (void)co_await request.send();
  answered = true;
}

// Runs the desktop shell far enough to draw its bar and the power menu under it.
//
// `--smoke` opens the panel, paints the bar, opens the menu as though the power icon had been
// pressed, paints that, and exits. What it proves is the one path nothing else covers: the shell
// asking for an overlay, placing it under the icon, and drawing into it. The bar's own layout and
// the icon's hit testing are checked on the build machine, and the overlay protocol is checked by
// useWindows; this is the two of them joined up.
static desktop::base::Task shellSmoke(desktop::base::Executor &executor,
                                      desktop::rpc::Loader::Client &loader, int &failures) {
  auto request = loader.launchRequest();
  request.setName("Shell");
  auto arguments = request.initArguments(2);
  arguments.set(0, "Shell");
  arguments.set(1, "--smoke");

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching the shell failed with %ld.\n", static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process shell{desktop::base::ProcessRef(launched.handles.process)};
  auto ended = co_await desktop::base::Awaitable(executor, shell.handle());
  if (ended != desktop::SystemCallError::kSuccess) {
    debugf("  waiting for the shell failed with %ld.\n", static_cast<long>(ended));
    ++failures;
    executor.stop();
    co_return;
  }

  long code = -1;
  try {
    code = shell.exitCode();
  } catch (const std::exception &thrown) {
    debugf("  reading the shell's exit code failed: %s\n", thrown.what());
  }

  if (code != 0) {
    desktop::base::logError("The shell's smoke run exited with %ld.", code);
    ++failures;
  }

  executor.stop();
}

static int useShell() {
  debugf("Drawing the desktop bar and the power menu:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  executor.spawn(shellSmoke(executor, loader, failures));
  executor.run();
  transport.stop();

  desktop::base::handleClose(channel);
  return failures;
}

// An overlay is a window whose place is its own, and whose presence changes nothing else.
//
// What is checked is the whole of what the role adds: the rectangle is granted, one larger than the
// screen is held inside it rather than refused, a tiled window beside it is configured as though
// the overlay were not there, and setGeometry is refused on a window that is not one. Where it is
// drawn and what it is pointed at are the scene's and the seat's, and are checked on the build
// machine. See services/windows.md.
static desktop::base::Task overlayCaller(desktop::base::Executor &executor,
                                         desktop::rpc::Compositor::Client &compositor,
                                         uint32_t displayWidth, uint32_t displayHeight,
                                         int &failures) {
  auto make = [&compositor](const char *title,
                            ::WindowRole role) -> desktop::base::Async<desktop::ChannelHandle> {
    auto request = compositor.createWindowRequest();
    request.setTitle(title);
    request.setRole(role);

    auto made = co_await request.send();
    co_return made.ok() ? made.handles.window : desktop::ChannelHandle();
  };

  auto tiledChannel = co_await make("Overlay neighbour", ::WindowRole::TILED);
  auto overlayChannel = co_await make("Overlay", ::WindowRole::OVERLAY);
  if (!tiledChannel.isValid() || !overlayChannel.isValid()) {
    debugf("  the compositor would not make a tiled window and an overlay.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Channel tiled{desktop::base::ChannelRef(tiledChannel)};
  desktop::base::Channel overlay{desktop::base::ChannelRef(overlayChannel)};
  desktop::base::rpc::Client tiledTransport(executor, tiled.handle(),
                                            desktop::rpc::Window::kInterfaceId);
  desktop::base::rpc::Client overlayTransport(executor, overlay.handle(),
                                              desktop::rpc::Window::kInterfaceId);
  desktop::rpc::Window::Client tiledClient(tiledTransport);
  desktop::rpc::Window::Client overlayClient(overlayTransport);
  tiledTransport.start();
  overlayTransport.start();

  auto configuration = [](desktop::rpc::Window::Client &client)
      -> desktop::base::Async<std::pair<uint32_t, uint32_t>> {
    auto request = client.configureRequest();
    request.setSince(0);

    auto answered = co_await request.send();
    co_return answered.ok()
        ? std::pair{answered.results().getWidth(), answered.results().getHeight()}
        : std::pair{0u, 0u};
  };

  // The tiled window alone on the screen, which is what it has to still be afterwards.
  auto before = co_await configuration(tiledClient);

  auto place =
      [&overlayClient](int32_t x, int32_t y, uint32_t width,
                       uint32_t height) -> desktop::base::Async<desktop::window::Rectangle> {
    auto request = overlayClient.setGeometryRequest();
    request.setX(x);
    request.setY(y);
    request.setWidth(width);
    request.setHeight(height);

    auto answered = co_await request.send();
    if (!answered.ok()) {
      co_return desktop::window::Rectangle{};
    }

    co_return desktop::window::Rectangle{static_cast<uint32_t>(answered.results().getX()),
                                         static_cast<uint32_t>(answered.results().getY()),
                                         answered.results().getWidth(),
                                         answered.results().getHeight()};
  };

  auto granted = co_await place(20, 20, 120, 80);
  if ((granted.x != 20) || (granted.y != 20) || (granted.width != 120) || (granted.height != 80)) {
    debugf("  an overlay that fits was placed at %u,%u %ux%u.\n", granted.x, granted.y,
           granted.width, granted.height);
    ++failures;
  }

  // The tiled window is laid out as though the overlay were not there, because it is not in the
  // layout at all. That is the difference between an overlay and a second tile.
  auto after = co_await configuration(tiledClient);
  if (after != before) {
    debugf("  the tiled window changed from %ux%u to %ux%u when an overlay was placed.\n",
           before.first, before.second, after.first, after.second);
    ++failures;
  }

  // Held inside the screen rather than refused: a menu that would not fit is still a menu.
  auto oversized = co_await place(0, 0, displayWidth * 2, displayHeight * 2);
  if (oversized.empty() || (oversized.width > displayWidth) || (oversized.height > displayHeight)) {
    debugf("  an overlay larger than the screen came back as %ux%u on a %ux%u screen.\n",
           oversized.width, oversized.height, displayWidth, displayHeight);
    ++failures;
  }

  // And a tiled window's place is not its own to choose.
  auto refused = tiledClient.setGeometryRequest();
  refused.setX(0);
  refused.setY(0);
  refused.setWidth(10);
  refused.setHeight(10);
  if ((co_await refused.send()).ok()) {
    debugf("  a tiled window was allowed to place itself.\n");
    ++failures;
  }

  tiledTransport.stop();
  overlayTransport.stop();
  executor.stop();
}

static int useWindows() {
  if (auto failures = desktop::testWindowPresentation()) {
    return failures;
  }
  debugf("Drawing in a window:\n");

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;

  // What the screen is now, asked of the display itself. The compositor lays a window out on
  // whatever this says, so it is what the window's own size has to agree with.
  uint32_t displayWidth = 0;
  uint32_t displayHeight = 0;

  {
    desktop::ChannelHandle devices;
    if (auto status = openService("devices", devices);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  opening \"devices\" failed with %ld.\n", static_cast<long>(status));
      return 1;
    }

    desktop::ChannelHandle device;
    {
      desktop::base::rpc::Client transport(executor, devices,
                                           desktop::rpc::DeviceRegistry::kInterfaceId);
      desktop::rpc::DeviceRegistry::Client registry(transport);
      transport.start();
      executor.spawn(openDevice(executor, registry, "display/0", device, failures));
      executor.run();
      transport.stop();
    }

    desktop::base::handleClose(devices);

    if (!device.isValid()) {
      debugf("  nothing answers to display/0, and the build gives both machines one.\n");
      return 1;
    }

    desktop::base::rpc::Client transport(executor, device, desktop::rpc::Display::kInterfaceId);
    desktop::rpc::Display::Client display(transport);
    transport.start();
    executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Display::Client &display,
                      uint32_t &width, uint32_t &height) -> desktop::base::Task {
      auto mode = co_await display.modeRequest().send();
      if (mode.ok()) {
        width = mode.results().getWidth();
        height = mode.results().getHeight();
      }
      executor.stop();
    }(executor, display, displayWidth, displayHeight));
    executor.run();
    transport.stop();
    desktop::base::handleClose(device);
  }

  if (!displayWidth || !displayHeight) {
    debugf("  the display reported no mode to lay a window out on.\n");
    return 1;
  }

  desktop::ChannelHandle channel;
  if (auto status = openService("windows", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"windows\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  {
    desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client compositor(transport);
    transport.start();
    executor.spawn(windowCaller(executor, compositor, displayWidth, displayHeight, failures));
    executor.run();
    transport.stop();
  }

  desktop::base::handleClose(channel);

  {
    desktop::ChannelHandle overlays;
    if (auto status = openService("windows", overlays);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  opening \"windows\" for the overlay case failed with %ld.\n",
             static_cast<long>(status));
      return failures + 1;
    }

    desktop::base::rpc::Client transport(executor, overlays,
                                         desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client compositor(transport);
    transport.start();
    executor.spawn(overlayCaller(executor, compositor, displayWidth, displayHeight, failures));
    executor.run();
    transport.stop();
    desktop::base::handleClose(overlays);
  }

  // A configure for the generation a window is already on stays pending, which is what makes a
  // client unable to miss a change that happened while it was drawing.
  //
  // Out here rather than in the coroutine above, because the call is deliberately never answered:
  // stopping a transport wakes what is waiting on it, and everything that waking touches has to
  // still exist when the executor next runs. Locals of this function do; locals of a coroutine
  // that has already returned do not.
  {
    desktop::ChannelHandle watched;
    if (auto status = openService("windows", watched);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  opening \"windows\" a second time failed with %ld.\n", static_cast<long>(status));
      return failures + 1;
    }

    desktop::base::rpc::Client compositorTransport(executor, watched,
                                                   desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client compositor(compositorTransport);
    compositorTransport.start();

    desktop::ChannelHandle windowChannel;
    executor.spawn(makeWindow(executor, compositor, "Test watcher", windowChannel, failures));
    executor.run();

    if (!windowChannel.isValid()) {
      compositorTransport.stop();
      desktop::base::handleClose(watched);
      return failures + 1;
    }

    desktop::base::Channel window{desktop::base::ChannelRef(windowChannel)};
    desktop::base::rpc::Client windowTransport(executor, window.handle(),
                                               desktop::rpc::Window::kInterfaceId);
    desktop::rpc::Window::Client client(windowTransport);
    windowTransport.start();

    uint32_t generation = 0;
    executor.spawn(askConfiguration(executor, client, 0, generation, failures));
    executor.run();

    auto answered = false;
    executor.spawn(watchConfiguration(client, generation, answered));

    // A round trip behind it, which is what proves the connection is answering at all.
    uint32_t again = 0;
    executor.spawn(askConfiguration(executor, client, 0, again, failures));
    executor.run();

    if (answered) {
      debugf("  a configure for the current generation was answered, and nothing had changed.\n");
      ++failures;
    }

    if (again != generation) {
      debugf("  two configures for generation zero answered %u and %u.\n", generation, again);
      ++failures;
    }

    // Let the outstanding call go while everything it names is still here. Stopping the transport
    // queues its resumption rather than running it.
    windowTransport.stop();
    compositorTransport.stop();
    executor.drain();
  }

  // Exercise libwindow through the compositor service as well. It
  // opens the compositor itself, so it is a second client rather than a second window on the
  // first -- which is also what proves two of them can be composited at once.
  {
    desktop::window::Window window(executor);
    auto opened = false;

    executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &window,
                      bool &opened) -> desktop::base::Task {
      opened = co_await window.open("Test library");
      executor.stop();
    }(executor, window, opened));
    executor.run();

    if (!opened || !window.valid()) {
      debugf("  the window library could not open a window.\n");
      return failures + 1;
    }

    // Choosing a cursor by name, against the Compositor's own Cursors set: every name the build
    // generated is one it has, the empty name is the arrow, and a name it does not have is refused.
    auto cursors = true;
    executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &window,
                      bool &cursors) -> desktop::base::Task {
      namespace names = desktop::icons::cursors;
      for (auto name : {names::kArrow, names::kBusy, names::kResizeEw, names::kResizeNesw,
                        names::kResizeNs, names::kResizeNwse, names::kText}) {
        cursors &= co_await window.setCursor(name);
      }
      cursors &= co_await window.setCursor("");
      cursors &= !co_await window.setCursor("no-such-cursor");
      cursors &= !co_await window.setCursor(std::string(200, 'x'));
      executor.stop();
    }(executor, window, cursors));
    executor.run();

    if (!cursors) {
      debugf("  choosing a cursor by name did not answer as it should.\n");
      ++failures;
    }

    auto committed = true;
    executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &window,
                      bool &committed) -> desktop::base::Task {
      for (uint32_t iteration = 0; iteration < 12; ++iteration) {
        // Discarding a lease must not consume another compositor buffer.
        {
          auto discarded = co_await window.acquire();
          committed &= discarded.valid();
        }
        auto frame = co_await window.acquire();
        if (!frame.valid()) {
          committed = false;
          break;
        }
        auto overlap = co_await window.acquire();
        committed &= !overlap.valid();
        const auto surface = frame.surface();
        committed &= surface.width == frame.configuration().pixelWidth() &&
                     surface.height == frame.configuration().pixelHeight();
        for (uint32_t y = 0; y < surface.height; ++y) {
          for (uint32_t x = 0; x < surface.width; ++x) {
            surface.rowAt(y)[x] = 0x00204060 + iteration;
          }
        }
        desktop::window::Rectangle whole{0, 0, surface.width, surface.height};
        committed &= co_await window.commit(std::move(frame), &whole, 1) ==
                     desktop::window::CommitResult::kPresented;
        committed &= !frame.valid();
      }
      executor.stop();
    }(executor, window, committed));
    executor.run();

    if (!committed) {
      debugf("  the window library could not show a frame.\n");
      ++failures;
    }
    window.stop();
    executor.drain();
    window.close();
  }

  return failures;
}

// The pointer device class. See services/windows.md; the compositor is what turns these into a
// cursor, and this checks the device underneath it.
static desktop::base::Task pointerCaller(desktop::base::Executor &executor,
                                         desktop::rpc::Pointer::Client &pointer, int &failures,
                                         bool relative) {
  auto axes = co_await pointer.axesRequest().send();
  if (!axes.ok()) {
    debugf("  asking pointer/0 what it reports in failed with %ld.\n",
           static_cast<long>(axes.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto absolute = axes.results().getAbsolute();
  auto width = axes.results().getWidth();
  auto height = axes.results().getHeight();

  // Which kind of device the build gave this machine, decided by which driver took it rather than
  // assumed: every set but the PC's second one asks for a tablet, so that the pointer says where it
  // is rather than how far it moved, and the PC's second set has the mouse behind its PS/2
  // controller. A device reporting the other kind is a device that was matched wrongly.
  if (absolute == relative) {
    debugf("  pointer/0 reports %s motion, and the build asks for the other.\n",
           absolute ? "absolute" : "relative");
    ++failures;
  }

  // An absolute device with no range is one nothing could scale onto a screen, which the driver is
  // meant to have declined rather than published; a relative one has no range to report at all.
  if (absolute ? (!width || !height) : (width || height)) {
    debugf("  a %s pointer whose axes are %ux%u.\n", absolute ? "absolute" : "relative", width,
           height);
    ++failures;
  }

  // Nothing is read. There is no one at the keyboard in a headless run, so a read would be a call
  // that never returns; what the events mean is checked where the cursor is, not here.
  debugf("  pointer/0 is %s in %ux%u.\n", absolute ? "absolute" : "relative", width, height);
  executor.stop();
}

// What a USB HID device says it will report. The parser is drivers/usbhid's, compiled in here as
// well: the two devices QEMU has exercise two descriptors between them, and what the arithmetic
// does with report ids, sixteen bit fields and negative ranges is only checkable against
// descriptors written out by hand.
static int readHidReports() {
  debugf("Reading HID report descriptors:\n");
  int failures = 0;

  // A boot keyboard: eight modifier bits, a reserved byte, five LED bits going the other way, and
  // six slots each naming a key that is down.
  static const unsigned char kKeyboard[] = {
      0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15,
      0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08,
      0x81, 0x01, 0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91,
      0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00,
      0x26, 0xff, 0x00, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xc0,
  };

  desktop::usb_hid::ReportMap keyboard;
  if (!keyboard.parse(kKeyboard, sizeof(kKeyboard))) {
    debugf("  a boot keyboard descriptor would not parse.\n");
    return 1;
  }

  // The LED items are output items, and output reports have a report of their own: counting them
  // here would put every key slot eight bits from where the device will send it.
  if (keyboard.identified() || (keyboard.length(0) != 8)) {
    debugf("  a boot keyboard report is %llu byte(s), with%s ids.\n",
           static_cast<unsigned long long>(keyboard.length(0)), keyboard.identified() ? "" : "out");
    ++failures;
  }

  const desktop::usb_hid::Field *shift = nullptr;
  const desktop::usb_hid::Field *keys = nullptr;
  for (const auto &field : keyboard.fields()) {
    if (field.usagePage != desktop::usb_hid::kPageKeyboard) {
      continue;
    }
    if (field.variable && (field.usage == 0xe1)) {
      shift = &field;
    } else if (!field.variable) {
      keys = &field;
    }
  }

  if (!shift || !keys) {
    debugf("  a boot keyboard describes neither its modifiers nor its keys.\n");
    return failures + 1;
  }

  // Left shift is the second modifier bit, and the six key slots start at the third byte.
  if ((shift->offset != 1) || (shift->size != 1) || (keys->offset != 16) || (keys->size != 8) ||
      (keys->count != 6) || (keys->usageMinimum != 0) || (keys->usageMaximum != 0x65)) {
    debugf("  the keyboard's shift is %u bit(s) at %u and its keys %u slot(s) of %u at %u.\n",
           shift->size, shift->offset, keys->count, keys->size, keys->offset);
    ++failures;
  }

  // Left shift held with A down, which is what the device sends for a capital A.
  static const unsigned char kTyped[] = {0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
  if (!desktop::usb_hid::fieldValue(*shift, kTyped, sizeof(kTyped)) ||
      (desktop::usb_hid::fieldValue(*keys, kTyped, sizeof(kTyped), 0) != 4) ||
      desktop::usb_hid::fieldValue(*keys, kTyped, sizeof(kTyped), 1)) {
    debugf("  shift and A read back as %ld and %ld.\n",
           static_cast<long>(desktop::usb_hid::fieldValue(*shift, kTyped, sizeof(kTyped))),
           static_cast<long>(desktop::usb_hid::fieldValue(*keys, kTyped, sizeof(kTyped), 0)));
    ++failures;
  }

  // A tablet, under a report id: three buttons, five bits of padding, two sixteen bit absolute
  // axes and a wheel that counts either way.
  static const unsigned char kTablet[] = {
      0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x07, 0x09, 0x01, 0xa1, 0x00, 0x05,
      0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01,
      0x81, 0x02, 0x95, 0x01, 0x75, 0x05, 0x81, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09,
      0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0x09,
      0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0,
  };

  desktop::usb_hid::ReportMap tablet;
  if (!tablet.parse(kTablet, sizeof(kTablet))) {
    debugf("  a tablet descriptor would not parse.\n");
    return failures + 1;
  }

  if (!tablet.identified() || (tablet.length(7) != 6) || tablet.length(0)) {
    debugf("  the tablet's report 7 is %llu byte(s) and its report 0 is %llu.\n",
           static_cast<unsigned long long>(tablet.length(7)),
           static_cast<unsigned long long>(tablet.length(0)));
    ++failures;
  }

  const desktop::usb_hid::Field *x = nullptr;
  const desktop::usb_hid::Field *wheel = nullptr;
  const desktop::usb_hid::Field *left = nullptr;
  for (const auto &field : tablet.fields()) {
    if ((field.usagePage == desktop::usb_hid::kPageGenericDesktop) &&
        (field.usage == desktop::usb_hid::kUsageX)) {
      x = &field;
    } else if ((field.usagePage == desktop::usb_hid::kPageGenericDesktop) &&
               (field.usage == desktop::usb_hid::kUsageWheel)) {
      wheel = &field;
    } else if ((field.usagePage == desktop::usb_hid::kPageButton) && (field.usage == 1)) {
      left = &field;
    }
  }

  if (!x || !wheel || !left) {
    debugf("  the tablet describes no position, wheel or button.\n");
    return failures + 1;
  }

  if ((x->reportId != 7) || (x->offset != 8) || (x->size != 16) || x->relative ||
      (x->logicalMaximum != 32767) || (wheel->offset != 40) || !wheel->relative ||
      (wheel->logicalMinimum != -127)) {
    debugf("  x is %u bit(s) at %u to %ld, and the wheel is at %u from %ld.\n", x->size, x->offset,
           static_cast<long>(x->logicalMaximum), wheel->offset,
           static_cast<long>(wheel->logicalMinimum));
    ++failures;
  }

  // The body of a report: the left button down, the pen two thirds across and at the far edge, and
  // the wheel two detents towards the reader -- which is where a signed field earns its sign.
  static const unsigned char kMoved[] = {0x01, 0x00, 0x40, 0xff, 0x7f, 0xfe};
  auto place = desktop::usb_hid::fieldValue(*x, kMoved, sizeof(kMoved));
  auto turned = desktop::usb_hid::fieldValue(*wheel, kMoved, sizeof(kMoved));
  if ((place != 16384) || (turned != -2) ||
      !desktop::usb_hid::fieldValue(*left, kMoved, sizeof(kMoved))) {
    debugf("  the tablet reads back at %ld with the wheel at %ld.\n", static_cast<long>(place),
           static_cast<long>(turned));
    ++failures;
  }

  // A field the report is too short to hold reads as nothing rather than as whatever follows it.
  if (desktop::usb_hid::fieldValue(*wheel, kMoved, 4)) {
    debugf("  a field past the end of a report read as something.\n");
    ++failures;
  }

  // An item whose data runs past the end of the descriptor, which is the malformed case a device
  // could send at any time.
  static const unsigned char kTruncated[] = {0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x26, 0xff};
  desktop::usb_hid::ReportMap truncated;
  if (truncated.parse(kTruncated, sizeof(kTruncated))) {
    debugf("  a descriptor that ends mid-item parsed anyway.\n");
    ++failures;
  }

  debugf("  a keyboard of %llu field(s) and a tablet of %llu, both as described.\n",
         static_cast<unsigned long long>(keyboard.fields().size()),
         static_cast<unsigned long long>(tablet.fields().size()));
  return failures;
}

static int usePointer() {
  debugf("Asking the pointer what it is:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("devices", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"devices\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  bool relative = false;
  desktop::ChannelHandle device;

  {
    desktop::base::rpc::Client transport(executor, channel,
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client devices(transport);
    transport.start();
    executor.spawn([](desktop::base::Executor &executor,
                      desktop::rpc::DeviceRegistry::Client &devices, bool &relative,
                      int &failures) -> desktop::base::Task {
      auto request = devices.describeRequest();
      request.setClass("pointer");
      auto response = co_await request.send();
      if (!response.ok() || response.results().getDevices().size() != 1) {
        desktop::base::logError("Expected exactly one bound pointer.");
        ++failures;
      } else {
        auto name = response.results().getDevices()[0].getDriver();
        relative = std::string_view(name.cStr()) == "driver.ps2-mouse";
        desktop::base::logInfo("Pointer test driver: %s", name.cStr());
      }
      executor.stop();
    }(executor, devices, relative, failures));
    executor.run();
    executor.spawn(openDevice(executor, devices, "pointer/0", device, failures));
    executor.run();
    transport.stop();
  }

  desktop::base::handleClose(channel);

  if (!device.isValid()) {
    debugf("  nothing answers to pointer/0, and the build gives both machines one.\n");
    return 1;
  }

  desktop::base::rpc::Client transport(executor, device, desktop::rpc::Pointer::kInterfaceId);
  desktop::rpc::Pointer::Client pointer(transport);
  transport.start();
  executor.spawn(pointerCaller(executor, pointer, failures, relative));
  executor.run();

  desktop::base::handleClose(device);
  return failures;
}

static int useDisplay() {
  debugf("Drawing on the display:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("devices", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"devices\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  bool firmware = false;
  desktop::ChannelHandle device;

  {
    desktop::base::rpc::Client transport(executor, channel,
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client devices(transport);
    transport.start();
    executor.spawn([](desktop::base::Executor &executor,
                      desktop::rpc::DeviceRegistry::Client &devices, bool &firmware,
                      int &failures) -> desktop::base::Task {
      auto request = devices.describeRequest();
      request.setClass("display");
      auto response = co_await request.send();
      if (!response.ok() || response.results().getDevices().size() != 1) {
        desktop::base::logError("Expected exactly one bound display.");
        ++failures;
      } else {
        auto name = response.results().getDevices()[0].getDriver();
        firmware = std::string_view(name.cStr()) == "driver.firmware-framebuffer";
        desktop::base::logInfo("Display test driver: %s", name.cStr());
      }
      executor.stop();
    }(executor, devices, firmware, failures));
    executor.run();
    executor.spawn(openDevice(executor, devices, "display/0", device, failures));
    executor.run();
    transport.stop();
  }

  desktop::base::handleClose(channel);

  if (!device.isValid()) {
    debugf("  nothing answers to display/0, and the build gives both machines one.\n");
    return 1;
  }

  desktop::base::rpc::Client transport(executor, device, desktop::rpc::Display::kInterfaceId);
  desktop::rpc::Display::Client display(transport);
  transport.start();
  executor.spawn(displayCaller(executor, display, failures, firmware));
  executor.run();

  desktop::base::handleClose(device);
  return failures;
}

// Opens the volume registry and checks the partitions discovered from block devices.
static desktop::base::Task volumeRegistryCaller(desktop::base::Executor &executor,
                                                desktop::rpc::VolumeRegistry::Client &volumes,
                                                int &failures) {
  auto listed = co_await volumes.listRequest().send();
  if (!listed.ok()) {
    debugf("  listing volumes failed with %ld.\n", static_cast<long>(listed.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto names = listed.results().getVolumes();
  printf("Partition layer found %u volume(s):\n", names.size());
  for (auto name : names) {
    printf("  %s\n", name.cStr());
  }

  // The build gives both machines three disks of one partition each, so a machine that found
  // nothing either did not read a table or read one wrongly.
  if (!names.size()) {
    debugf("  the volume image the build makes has a partition, and nothing found it.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  auto openRequest = volumes.openRequest();
  openRequest.setName(names[0]);

  auto opened = co_await openRequest.send();
  if (!opened.ok()) {
    debugf("  opening %s failed with %ld.\n", names[0].cStr(), static_cast<long>(opened.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.handles.volume,
                                       desktop::rpc::Block::kInterfaceId);
  desktop::rpc::Block::Client volume(transport);
  transport.start();

  auto described = co_await volume.infoRequest().send();
  if (!described.ok()) {
    debugf("  asking %s about itself failed with %ld.\n", names[0].cStr(),
           static_cast<long>(described.status()));
    ++failures;
    transport.stop();
    desktop::base::handleClose(opened.handles.volume);
    executor.stop();
    co_return;
  }

  auto blocks = described.results().getBlockCount();
  printf("  %s: %llu blocks of %u bytes.\n", names[0].cStr(),
         static_cast<unsigned long long>(blocks), described.results().getBlockSize());

  constexpr size_t kBufferSize = 0x1000;
  auto buffer = desktop::base::PagesetRef::create(kBufferSize);
  buffer.alloc(0, kBufferSize);

  auto vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kBufferSize);
  auto mapped = reinterpret_cast<const unsigned char *>(
      vmar.map(buffer, kBufferSize, desktop::MemoryPermissions::kReadWrite,
               desktop::MemoryCache::kWriteBack, 0, vmar.start()));

  // Block zero of a volume is the volume's own first block and not the disk's, which is the whole
  // of what this layer does. What is there is whichever format the build put on this volume: the
  // FAT boot sector tools/mkfatimage.py had mtools write, or the desktopfs superblock
  // tools/mkdesktopfs.py wrote.
  //
  // Both rather than the first one, because which volume the partition layer calls volume/0 is the
  // order this machine's transports report their devices in, and that is not the same on both
  // machines -- the same reason fileSystemCaller finds the system volume by asking rather than by
  // assuming. What is being checked is that this is a volume's first block and not the disk's, and
  // either format's header says so: the master boot record that would be there instead carries
  // neither a sensible sector size nor the desktopfs magic.
  auto copy = buffer.duplicate(desktop::PagesetRights::kAll);

  auto request = volume.readRequest();
  request.setBlock(0);
  request.setCount(1);
  request.setOffset(0);
  request.handles.buffer = copy.handle();

  auto answer = co_await request.send();
  if (!answer.ok() || (answer.results().getTransferred() != 1)) {
    debugf("  reading the volume's first block failed with %ld.\n",
           static_cast<long>(answer.status()));
    ++failures;
  } else {
    copy.release();

    uint16_t signature = static_cast<uint16_t>(mapped[510] | (mapped[511] << 8));
    uint16_t bytesPerSector = static_cast<uint16_t>(mapped[11] | (mapped[12] << 8));
    bool fat = (signature == 0xaa55) && (bytesPerSector == 512);
    bool desktopfs = !memcmp(mapped, "DTOPFS\0\0", 8);

    debugf("  its first block reads \"%.8s\", %u bytes to a sector, signature %04x.\n", mapped + 3,
           bytesPerSector, signature);

    if (!fat && !desktopfs) {
      debugf("  that is not the first block of either volume the build makes.\n");
      ++failures;
    }
  }

  // And the bound, which is the other half of what a partition is. A caller holding a volume holds
  // the disk's channel at one remove, so a block past the end of the partition has to be refused
  // here rather than passed on to a disk that would happily read it.
  auto beyond = buffer.duplicate(desktop::PagesetRights::kAll);

  auto refused = volume.readRequest();
  refused.setBlock(blocks);
  refused.setCount(1);
  refused.setOffset(0);
  refused.handles.buffer = beyond.handle();
  beyond.release();

  auto declined = co_await refused.send();
  debugf("  reading one block past the end of %s said %ld.\n", names[0].cStr(),
         static_cast<long>(declined.status()));
  if (declined.ok()) {
    debugf("  a volume must not answer for a block outside itself.\n");
    ++failures;
  }

  // Several reads at once, which is what a file system doing demand paging asks for.
  //
  // Not a speed check: it is the check that a request arriving while others are outstanding is
  // queued rather than refused. Everything under this used to answer the second one kNotReady,
  // which is an answer a page fault has no way to act on. Ten is more than the driver has slots
  // for, so the last of them wait for one to come back.
  constexpr uint32_t kAtOnce = 10;
  constexpr size_t kOverlapPage = 0x1000;
  constexpr size_t kOverlapSize = kAtOnce * kOverlapPage;

  auto overlapping = desktop::base::PagesetRef::create(kOverlapSize);
  overlapping.alloc(0, kOverlapSize);

  auto overlapVmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kOverlapSize);
  auto landed = reinterpret_cast<const unsigned char *>(
      overlapVmar.map(overlapping, kOverlapSize, desktop::MemoryPermissions::kReadWrite,
                      desktop::MemoryCache::kWriteBack, 0, overlapVmar.start()));

  std::vector<desktop::rpc::Block::ReadSend> sent;
  sent.reserve(kAtOnce);

  for (uint32_t index = 0; index < kAtOnce; ++index) {
    auto share = overlapping.duplicate(desktop::PagesetRights::kAll);

    auto concurrent = volume.readRequest();
    concurrent.setBlock(0);
    concurrent.setCount(1);
    concurrent.setOffset(uint64_t{index} * kOverlapPage);
    concurrent.handles.buffer = share.handle();
    share.release();

    // Sent here and awaited below: the call is written before there is anything to wait on, so by
    // the end of this loop every one of them is outstanding.
    sent.push_back(concurrent.send());
  }

  uint32_t answered = 0;
  for (uint32_t index = 0; index < kAtOnce; ++index) {
    auto answer = co_await sent[index];
    if (!answer.ok() || (answer.results().getTransferred() != 1)) {
      debugf("  one of %u overlapping reads said %ld.\n", kAtOnce,
             static_cast<long>(answer.status()));
      ++failures;
      continue;
    }

    // Every one of them read the volume's first block, so every one of them has to have landed it
    // -- which is said by comparing against the copy read on its own above rather than by looking
    // for anything in particular, so that this checks the reads against each other and not the
    // volume against a format.
    const auto *at = landed + uint64_t{index} * kOverlapPage;
    if (memcmp(at, mapped, 512) != 0) {
      debugf("  overlapping read %u landed something other than the first block.\n", index);
      ++failures;
      continue;
    }

    ++answered;
  }

  debugf("  %u of %u overlapping reads of one volume were answered.\n", answered, kAtOnce);

  transport.stop();
  desktop::base::handleClose(opened.handles.volume);
  executor.stop();
  co_return;
}

// The statistics service, checked against the system calls it relays.
//
// That comparison is the point of the suite. The claim the service makes is that it is the one
// place each answer lives -- so what it says has to be what the kernel says, and a service that had
// quietly become a second answer would show up here and nowhere else.
static desktop::base::Task statsCaller(desktop::base::Executor &executor,
                                       desktop::rpc::Stats::Client &stats, int &failures) {
  auto memory = co_await stats.memoryRequest().send();
  if (!memory.ok()) {
    debugf("  memory failed with %ld.\n", static_cast<long>(memory.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::SystemMemoryInfo direct = {};
  desktop::base::systemMemoryInfo(&direct);

  auto reported = memory.results().getMemory();
  failures += reported.getTotalPages() != direct.totalPages;
  failures += reported.getPageSize() != direct.pageSize;
  failures += !reported.getPageSize();

  // The free and cached counts move between the two readings, so they are compared loosely. The
  // total and the page size cannot move at all, which is what makes those exact.
  constexpr uint64_t kSlack = 4096;
  auto near = [](uint64_t left, uint64_t right, uint64_t slack) {
    return (left > right) ? ((left - right) <= slack) : ((right - left) <= slack);
  };
  failures += !near(reported.getFreePages(), direct.freePages, kSlack);
  failures += !near(reported.getCachedPages(), direct.cachedPages, kSlack);

  auto processors = co_await stats.processorsRequest().send();
  if (!processors.ok()) {
    debugf("  processors failed with %ld.\n", static_cast<long>(processors.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::SystemProcessorInfo directProcessors[desktop::kMaxProcessorInfoCount];
  uint64_t upMicroseconds = 0;
  size_t processorCount = 0;
  desktop::base::systemProcessorInfo(directProcessors, desktop::kMaxProcessorInfoCount,
                                     &upMicroseconds, &processorCount);

  auto listedProcessors = processors.results().getProcessors();
  failures += listedProcessors.size() != processorCount;
  failures += !processors.results().getUpMicroseconds();

  for (auto processor : listedProcessors) {
    // Idle time is corrected for the quantum in flight, so it can exceed what the raw counter says
    // -- but never the uptime it is measured against.
    failures += processor.getIdleMicroseconds() > processors.results().getUpMicroseconds();
  }

  // Every process, in batches, the way a caller does it.
  std::vector<uint64_t> identities;
  std::vector<uint64_t> times;
  uint64_t cursor = 0;
  auto sawKernel = false;
  auto named = 0;

  for (;;) {
    auto request = stats.processesRequest();
    request.setCursor(cursor);

    auto answer = co_await request.send();
    if (!answer.ok()) {
      debugf("  processes failed with %ld.\n", static_cast<long>(answer.status()));
      ++failures;
      executor.stop();
      co_return;
    }

    for (auto process : answer.results().getProcesses()) {
      identities.push_back(process.getId());
      times.push_back(process.getProcessorMicroseconds());

      if (process.getSystem()) {
        sawKernel = !process.getId();
      }

      std::string name = process.getName().cStr();
      if ((name == "Loader") || (name == "Vfs") || (name == "Logger")) {
        ++named;
      }
    }

    if (!answer.results().getMore()) {
      break;
    }

    cursor = answer.results().getNext();
  }

  // The kernel is there, the services this suite is running alongside are there, and the walk came
  // back in ascending order with nothing repeated.
  failures += !sawKernel;
  failures += named != 3;
  failures += identities.size() < 4;
  for (size_t index = 1; index < identities.size(); ++index) {
    failures += identities[index] <= identities[index - 1];
  }

  // Nothing can have had more processor time than the machine has had processors to give.
  auto ceiling = processors.results().getUpMicroseconds() * listedProcessors.size();
  for (auto time : times) {
    failures += time > ceiling;
  }

  // And the identities are the ones the system call reports. Compared as a set rather than for
  // equality: a process can start or end between the two walks, and what is being checked is that
  // the service relays the list rather than inventing one.
  uint64_t after = 0;
  auto matched = 0;
  for (;;) {
    desktop::ProcessListEntry entries[desktop::kMaxProcessListBatch];
    size_t got = 0;
    if (desktop::base::processList(after, entries, desktop::kMaxProcessListBatch, &got) !=
        desktop::SystemCallError::kSuccess) {
      ++failures;
      break;
    }

    for (size_t index = 0; index < got; ++index) {
      if (std::find(identities.begin(), identities.end(), entries[index].id) != identities.end()) {
        ++matched;
      }
    }

    if (got < desktop::kMaxProcessListBatch) {
      break;
    }

    after = entries[got - 1].id + 1;
  }

  // Most of them, not all: the two walks are a moment apart.
  failures += matched < static_cast<int>(identities.size() - 2);

  // The mount table, which the namespace has held privately until now.
  auto mounted = co_await stats.mountsRequest().send();
  if (!mounted.ok()) {
    debugf("  mounts failed with %ld.\n", static_cast<long>(mounted.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto listedMounts = mounted.results().getMounts();
  failures += !listedMounts.size();

  auto sawSystem = false;
  std::vector<uint64_t> devices;
  for (auto mount : listedMounts) {
    std::string target = mount.getTarget().cStr();

    // Every target is an absolute path, every mount came from somewhere, and every one of them
    // knows which format read it.
    failures += target.empty() || (target.front() != '/');
    failures += !mount.getSource().size();
    failures += !mount.getFormat().size();
    failures += !mount.getService().size();

    // The device is the st_dev half of the pair stat() reports, so it cannot be zero -- zero means
    // "still on the current mount" in a Directory reply -- and no two mounts may share one.
    failures += !mount.getDevice();
    failures += std::find(devices.begin(), devices.end(), mount.getDevice()) != devices.end();
    devices.push_back(mount.getDevice());

    if (target == "/Desktop") {
      sawSystem = true;

      // The install this machine is running out of, and it is mounted so that nothing can change
      // it. See the note on Point::readOnly in the namespace.
      failures += !mount.getReadOnly();
      failures += std::string(mount.getFormat().cStr()) != "desktopfs";
    }
  }

  failures += !sawSystem;

  // A link is not a mount. /Home is a second name for a place on a volume that is already mounted
  // under /Volumes, so it must not appear here as a mount of its own -- and neither may /Volumes,
  // which the namespace serves itself.
  for (auto mount : listedMounts) {
    std::string target = mount.getTarget().cStr();
    failures += (target == "/Home") || (target == "/Volumes");
  }

  // The threads of one of the processes just listed. This process is the safe one to ask about:
  // anything else could have ended between the listing and the question, which is an ordinary
  // answer rather than a failure.
  uint64_t ownId = 0;
  uint64_t ownParent = 0;
  desktop::base::processGetIds(desktop::kCurrentProcess, &ownId, &ownParent);

  auto threadRequest = stats.threadsRequest();
  threadRequest.setProcess(ownId);
  auto threaded = co_await threadRequest.send();
  if (!threaded.ok()) {
    debugf("  threads failed with %ld.\n", static_cast<long>(threaded.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto listedThreads = threaded.results().getThreads();
  failures += !listedThreads.size();

  // **None of them is running, and that is the right answer.** A process asking about its own
  // threads over RPC cannot have a thread on a processor: the server is using it to answer.
  // Anything asking this of itself sees the same, and a caller expecting to find itself running
  // would be waiting for a state that is only ever true while nobody is looking.
  //
  // Not blocked, though, which is a different claim and not one to make. Writing the request is
  // what makes the server runnable, and the server can be given the processor before the asking
  // thread has travelled the few instructions from there to the wait it is heading for -- so the
  // asking thread is as likely to be queued as parked. Which of the two it is says nothing about
  // this interface; that neither of them is running is the whole of the point.
  auto running = 0;
  auto settled = 0;
  for (auto thread : listedThreads) {
    failures += !thread.getId();

    if (thread.getState() == ::ThreadState::RUNNING) {
      ++running;
    } else if ((thread.getState() == ::ThreadState::WAITING) ||
               (thread.getState() == ::ThreadState::READY)) {
      ++settled;
    }
  }

  failures += running != 0;

  // And every one of them is one of those two, rather than half started or part way out.
  failures += settled != static_cast<int>(listedThreads.size());

  // Identities come off the counter processes draw from, so no thread shares one with its process.
  for (auto thread : listedThreads) {
    failures += thread.getId() == ownId;
  }

  // An identity nothing has is kNotFound rather than an empty list, so that a caller can tell a
  // process with no threads from one that has gone.
  auto missingRequest = stats.threadsRequest();
  missingRequest.setProcess(999999);
  auto missing = co_await missingRequest.send();
  failures += missing.ok() || (missing.status() != desktop::SystemCallError::kNotFound);

  // Free space, for the mount every machine here has. desktopfs answers exactly, because it holds
  // the free map whole and this is a popcount of it.
  auto spaceRequest = stats.spaceRequest();
  spaceRequest.setTarget("/Desktop");
  auto room = co_await spaceRequest.send();
  if (!room.ok()) {
    debugf("  space failed with %ld.\n", static_cast<long>(room.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto reportedSpace = room.results().getSpace();
  failures += reportedSpace.getBlockSize() != 4096;
  failures += !reportedSpace.getTotalBlocks();
  failures += reportedSpace.getFreeBlocks() > reportedSpace.getTotalBlocks();

  // The system volume is sealed and full, so it has very little free -- but "very little" is a
  // property of this image rather than of the code, so what is checked is that the numbers are
  // consistent rather than what they are.
  failures += !reportedSpace.getFiles();

  // A target nothing is mounted at is kNotFound, and so is a path inside a mount: what a caller
  // has is a mount point, and answering for the nearest one above an arbitrary path would be
  // guessing which of two nested mounts was meant.
  auto nowhereRequest = stats.spaceRequest();
  nowhereRequest.setTarget("/nowhere");
  auto nowhere = co_await nowhereRequest.send();
  failures += nowhere.ok();

  // The devices and the allocator, which this service relays from two more places.
  auto describedDevices = co_await stats.devicesRequest().send();
  if (!describedDevices.ok()) {
    debugf("  devices failed with %ld.\n", static_cast<long>(describedDevices.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto listedDevices = describedDevices.results().getDevices();
  failures += !listedDevices.size();
  for (auto device : listedDevices) {
    // Every bound device has a name, a class and a driver that took it. The rest may legitimately
    // be absent: a device a bus published rather than firmware described has no register window.
    failures += !device.getName().size();
    failures += !device.getClass().size();
    failures += !device.getDriver().size();
  }

  auto describedAllocator = co_await stats.allocatorRequest().send();
  if (!describedAllocator.ok()) {
    debugf("  allocator failed with %ld.\n", static_cast<long>(describedAllocator.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto allocator = describedAllocator.results().getAllocator();
  failures += !allocator.getRegions().size();
  failures += allocator.getPageSize() != direct.pageSize;

  // The same invariant the system call side checks, through the service: what the service reports
  // has to still add up, which is what says it relayed rather than rebuilt.
  for (auto region : allocator.getRegions()) {
    uint64_t fromBlocks = 0;
    unsigned order = 0;
    for (auto blocks : region.getFreeBlocks()) {
      fromBlocks += uint64_t{blocks} << order;
      ++order;
    }

    failures += order != desktop::kAllocatorOrderCount;
    failures += fromBlocks != region.getFreePages();
  }

  desktop::base::logInfo("Statistics: %zu process(es), %u processor(s), %u mount(s), "
                         "%u device(s), %u thread(s) of its own, %llu page(s) free of %llu.",
                         identities.size(), listedProcessors.size(), listedMounts.size(),
                         listedDevices.size(), listedThreads.size(),
                         static_cast<unsigned long long>(reported.getFreePages()),
                         static_cast<unsigned long long>(reported.getTotalPages()));
  executor.stop();
}

static int useStats() {
  debugf("Asking what the machine says about itself:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("stats", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"stats\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Stats::kInterfaceId);
  desktop::rpc::Stats::Client stats(transport);

  transport.start();
  executor.spawn(statsCaller(executor, stats, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

static int useVolumes() {
  debugf("Asking what the partition layer found:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("volumes", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"volumes\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel,
                                       desktop::rpc::VolumeRegistry::kInterfaceId);
  desktop::rpc::VolumeRegistry::Client volumes(transport);

  transport.start();
  executor.spawn(volumeRegistryCaller(executor, volumes, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

// What tools/mkfatimage.py wrote into /Desktop/Test/Sectors.txt at one byte of it: the
// self-describing sector tools/mkdisk.py builds for every --fixture file.
static unsigned char expectedByte(uint64_t offset) {
  constexpr uint64_t kSectorSize = 512;
  auto sector = offset / kSectorSize;
  auto within = offset % kSectorSize;

  if (within < 8) {
    return static_cast<unsigned char>("DTOPDISK"[within]);
  }

  if (within < 16) {
    return static_cast<unsigned char>((sector >> (8 * (within - 8))) & 0xff);
  }

  return static_cast<unsigned char>(sector & 0xff);
}

// A file, mapped.
//
// Which is the whole of reading one: File.map answers with the pageset the file system keeps that
// file's pages in -- the cache itself rather than a copy of part of it -- so touching this memory
// is what fetches from the disk, and every byte after the first of a run costs nothing at all.
struct MappedFile {
  desktop::base::Pageset pages;
  desktop::base::Vmar vmar;
  const unsigned char *at = nullptr;
  uint64_t size = 0;

  // Where in the pageset the file begins, which is zero for a volume's file and not for the
  // archive's: the archive is one pageset holding every file, and each of them is a window onto it.
  uint64_t offset = 0;

  // What was mapped, which is the file rounded up to whole pages. The bytes between `size` and this
  // are the slack at the end of the last page, and map() promises they read as zero.
  uint64_t extent = 0;

  // Whether the kernel refused to place the window, which for a writable one asked of a read-only
  // mount is the expected answer rather than a failure.
  bool refused = false;

  bool ok() const { return at != nullptr; }
};

static desktop::base::Async<MappedFile> mapFile(desktop::rpc::File::Client &file,
                                                bool writable = false) {
  constexpr uint64_t kFilePage = 0x1000;
  MappedFile mapped;

  auto placed = co_await file.mapRequest().send();
  if (!placed.ok()) {
    co_return mapped;
  }

  auto window = placed.results().getOffset();
  mapped.offset = window;
  mapped.size = placed.results().getSize();
  mapped.extent = (mapped.size + kFilePage - 1) & ~(kFilePage - 1);
  if (!mapped.extent) {
    mapped.extent = kFilePage;
  }

  // A pageset arriving over a channel says nothing about how large it is, so what it is adopted as
  // is what the window says it has to be.
  mapped.pages = desktop::base::Pageset(
      desktop::base::PagesetRef(placed.handles.pages, static_cast<size_t>(window + mapped.extent)));
  mapped.vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace,
                                             static_cast<size_t>(mapped.extent));
  // A writable window is refused outright when the handle carries no write right, which is what a
  // read-only mount hands out -- so this is where the kernel, rather than the file system, is what
  // stops a write to the system volume.
  auto protection =
      writable ? desktop::MemoryPermissions::kReadWrite : desktop::MemoryPermissions::kRead;

  try {
    mapped.at = reinterpret_cast<const unsigned char *>(
        mapped.vmar.map(mapped.pages, static_cast<size_t>(mapped.extent), protection,
                        desktop::MemoryCache::kWriteBack, window, mapped.vmar.start()));
  } catch (...) {
    mapped.at = nullptr;
    mapped.refused = true;
  }

  co_return mapped;
}

// Walks the volume the build made and reads a file off it.
//
// Everything below is a capability rather than a path. Mounting produces a directory, and a
// directory produces the things in it -- so reaching Sectors.txt is three openings and not one
// string, and there is no name this could have been given that would have reached anywhere else.
static desktop::base::Task fileSystemCaller(desktop::base::Executor &executor,
                                            desktop::rpc::FileSystem::Client &fileSystem,
                                            int &failures) {
  // Which of the disks is the system's own, asked rather than assumed. Volumes are named by the
  // position the partition layer found them in, and that order is the order this machine's
  // transports report their devices in -- which is not the same on both machines. The identity is
  // the volume serial, which is what the boot configuration names and what does not move.
  constexpr const char *kSystemIdentifier = "desktopfs:9ea9a1d0-4c1f-4d9a-9a1e-7a5f0d2b6c31";
  constexpr unsigned kVolumesLookedAt = 8;

  std::string source;
  for (unsigned index = 0; index < kVolumesLookedAt; ++index) {
    char name[sizeof("volume/00")];
    snprintf(name, sizeof(name), "volume/%u", index);

    auto probeRequest = fileSystem.probeRequest();
    probeRequest.setSource(name);

    auto probed = co_await probeRequest.send();
    if (probed.ok() && probed.results().getRecognised() &&
        !strcmp(probed.results().getIdentifier().cStr(), kSystemIdentifier)) {
      source = name;
      break;
    }
  }

  if (source.empty()) {
    debugf("  no volume answers to the system identity %s.\n", kSystemIdentifier);
    ++failures;
    executor.stop();
    co_return;
  }

  // Read-only, which is what the namespace mounted it as and what this only means to read. Asking
  // for anything else would be asking a second time for access the first mount already settled.
  auto mountRequest = fileSystem.mountRequest();
  mountRequest.setSource(source.c_str());
  mountRequest.setReadOnly(true);

  auto mounted = co_await mountRequest.send();
  if (!mounted.ok()) {
    debugf("  mounting %s failed with %ld.\n", source.c_str(), static_cast<long>(mounted.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  // The label is what the namespace names a mount point after, so a volume that comes back without
  // one would land under a name nothing wrote.
  printf("Mounted %s as \"%s\" (%s).\n", source.c_str(), mounted.results().getLabel().cStr(),
         mounted.results().getIdentifier().cStr());
  if (!mounted.results().getLabel().size()) {
    debugf("  the volume the build makes is given a label.\n");
    ++failures;
  }
  if (!mounted.results().getReadOnly()) {
    debugf("  the system volume was not mounted read only.\n");
    ++failures;
  }

  desktop::base::rpc::Client rootTransport(executor, mounted.handles.root,
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  rootTransport.start();

  auto listRequest = root.listRequest();
  listRequest.setCursor(0);

  auto listed = co_await listRequest.send();
  if (!listed.ok()) {
    debugf("  listing the root failed with %ld.\n", static_cast<long>(listed.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  printf("  Root entries:\n");
  bool testFound = false;
  for (auto entry : listed.results().getEntries()) {
    printf("    %s%s\n", entry.getName().cStr(), (entry.getKind() == ::Kind::DIRECTORY) ? "/" : "");
    if (!strcmp(entry.getName().cStr(), "Test") && (entry.getKind() == ::Kind::DIRECTORY)) {
      testFound = true;
    }
  }

  if (!testFound) {
    debugf("  the system volume has a Test directory at its root, and nothing found it.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  // A long name spanning several records and a name mtools stored as eight-and-three both have to
  // come back as they were written.
  auto testRequest = root.openDirectoryRequest();
  testRequest.setName("Test");

  auto test = co_await testRequest.send();
  if (!test.ok()) {
    debugf("  opening Desktop/Test failed with %ld.\n", static_cast<long>(test.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client testTransport(executor, test.handles.directory,
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client testDirectory(testTransport);
  testTransport.start();

  // A name that has to have come from a long name record: the short one beside it is SECTORS TXT,
  // upper case and space padded, which is not what this asks for.
  auto openRequest = testDirectory.openRequest();
  openRequest.setName("Sectors.txt");

  auto opened = co_await openRequest.send();
  if (!opened.ok()) {
    debugf("  opening Desktop/Test/Sectors.txt failed with %ld.\n",
           static_cast<long>(opened.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client fileTransport(executor, opened.handles.file,
                                           desktop::rpc::File::kInterfaceId);
  desktop::rpc::File::Client file(fileTransport);
  fileTransport.start();

  auto described = co_await file.infoRequest().send();
  if (!described.ok()) {
    debugf("  asking about Sectors.txt failed with %ld.\n", static_cast<long>(described.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  constexpr uint64_t kExpectedSize = 600 * 512;
  auto size = described.results().getSize();
  printf("  Desktop/Test/Sectors.txt: %llu bytes.\n", static_cast<unsigned long long>(size));
  if (size != kExpectedSize) {
    debugf("  the file the build writes is %llu.\n",
           static_cast<unsigned long long>(kExpectedSize));
    ++failures;
  }

  auto mapped = co_await mapFile(file);
  if (!mapped.ok()) {
    debugf("  mapping Sectors.txt failed.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  // Every byte of it. Seventy-five pages is five runs, so this is five pager requests and the disk
  // reads behind each, and a wrong byte is the fetch path putting the volume's bytes in the wrong
  // place -- which for a format answering with one extent per file is the arithmetic being wrong.
  // Nothing here is a system call: the first touch of a run faults and the rest of the run is
  // already mapped by the time that fault returns.
  uint32_t wrong = 0;
  for (uint64_t index = 0; index < mapped.size; ++index) {
    if (mapped.at[index] != expectedByte(index)) {
      ++wrong;
    }
  }

  debugf("  Sectors.txt maps %llu bytes, %u of them wrong.\n",
         static_cast<unsigned long long>(mapped.size), wrong);
  failures += wrong != 0;

  // Offsets that line up with nothing: not a multiple of the sector size, not of the format's own
  // block size, and not of the page size either. A fetch that walks the tree correctly and one that
  // assumes alignment both work on a range that is aligned, which is why these are not.
  struct {
    uint64_t offset;
    uint32_t length;
  } const spans[] = {{1234, 5000}, {0, 40}, {kExpectedSize - 100, 100}};

  for (const auto &want : spans) {
    uint32_t bad = 0;
    for (uint32_t index = 0; index < want.length; ++index) {
      if (mapped.at[want.offset + index] != expectedByte(want.offset + index)) {
        ++bad;
      }
    }

    debugf("  %u bytes at %llu: %s.\n", want.length, static_cast<unsigned long long>(want.offset),
           bad ? "wrong" : "right");
    failures += bad != 0;
  }

  // The same file, asked for in a case nobody wrote it in. Looking a name up ignores case in every
  // format -- it is done once, in library/filesystem -- so both of these are the one name, and a
  // lookup comparing bytes would have answered this one kNotFound.
  auto shouted = testDirectory.openRequest();
  shouted.setName("SECTORS.TXT");

  auto again = co_await shouted.send();
  if (!again.ok()) {
    debugf("  opening SECTORS.TXT failed with %ld.\n", static_cast<long>(again.status()));
    ++failures;
  } else {
    desktop::base::rpc::Client againTransport(executor, again.handles.file,
                                              desktop::rpc::File::kInterfaceId);
    desktop::rpc::File::Client same(againTransport);
    againTransport.start();

    auto measured = co_await same.infoRequest().send();
    if (!measured.ok() || (measured.results().getSize() != size)) {
      debugf("  SECTORS.TXT is not the file Sectors.txt is.\n");
      ++failures;
    } else {
      debugf("  SECTORS.TXT reaches the same %llu bytes.\n",
             static_cast<unsigned long long>(measured.results().getSize()));
    }

    againTransport.stop();
    desktop::base::handleClose(again.handles.file);
  }

  // And the directories too, which are the same lookup: this is the name the volume holds as
  // "Test", asked for as nothing that appears on it.
  auto lowered = root.openDirectoryRequest();
  lowered.setName("tEST");

  auto folded = co_await lowered.send();
  debugf("  opening the root's tEST said %ld.\n", static_cast<long>(folded.status()));
  if (!folded.ok()) {
    ++failures;
  } else {
    desktop::base::handleClose(folded.handles.directory);
  }

  // And a name the directory does not hold, which is refused rather than answered with something.
  auto missing = testDirectory.openRequest();
  missing.setName("Nothing.txt");

  auto refused = co_await missing.send();
  debugf("  opening a name the directory does not hold said %ld.\n",
         static_cast<long>(refused.status()));
  if (refused.ok()) {
    ++failures;
  }

  fileTransport.stop();
  testTransport.stop();
  rootTransport.stop();
  executor.stop();
  co_return;
}

// The writable volume. Its label is what the namespace names its mount point after, so this is one
// name in two forms rather than two names.
constexpr const char *kDataVolume = "Data";

// The boot volume, which is FAT because firmware reads it and read only because it holds the
// kernel this machine is running. Named by the boot configuration, the way the system volume is.
constexpr const char *kBootVolume = "BOOT";
constexpr const char *kDataRoot = "/Volumes/Data";

// What a written byte should be, at one offset of the file the test writes.
//
// A pattern rather than a constant, so that a page written to the wrong place, a run written twice,
// or a page of zeroes left where bytes should be is a mismatch rather than something that happens
// to look right.
static unsigned char writtenByte(uint64_t offset) {
  return static_cast<unsigned char>((offset * 31 + (offset >> 8) * 7 + 1) & 0xff);
}

// What a volume's boot block says: what it calls itself, and where its data begins.
//
// This is the one place a test decodes the format itself, and it is deliberate. Reading a file back
// through the file system would read it out of the same cache it was written into, which says
// nothing about whether it reached the disk; reading the block the format says it is in says
// exactly that. And the label is what says which volume is which -- the two disks are enumerated in
// whichever order the machine's transports report them, which is not the same order on both
// machines, so a test that named a position would be testing a different disk on each.
struct VolumeHead {
  std::string label;
  uint64_t generation = 0;

  bool ok() const { return generation != 0; }
};

// Reads a run of a volume's blocks into a buffer the caller owns.
static desktop::base::Async<bool> readBlocks(desktop::rpc::Block::Client &block, uint64_t at,
                                             uint32_t count,
                                             const desktop::base::PagesetRef &into) {
  auto lent = into.duplicate(desktop::PagesetRights::kAll);
  auto request = block.readRequest();
  request.setBlock(at);
  request.setCount(count);
  request.setOffset(0);
  request.handles.buffer = lent.handle();
  lent.release();

  auto answer = co_await request.send();
  co_return answer.ok() && (answer.results().getTransferred() == count);
}

// What a volume calls itself and how far it has been written, read off its first blocks.
//
// Block zero is the superblock and never changes; the four after it are the checkpoint slots, one
// per generation in turn. The newest generation whose checksum validates is the volume, which is
// what a mount decides and what this repeats -- without the checksum, because what is being checked
// here is that a commit happened rather than that it was sound. See services/storage.md.
static desktop::base::Async<VolumeHead> readVolumeHead(desktop::rpc::Block::Client &block) {
  constexpr uint64_t kBlock = 4096;
  constexpr unsigned kSlots = 4;
  VolumeHead described;

  auto buffer = desktop::base::Pageset::create(kBlock);
  buffer.alloc(0, kBlock);

  auto vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kBlock);
  auto at = reinterpret_cast<const unsigned char *>(
      vmar.map(buffer, kBlock, desktop::MemoryPermissions::kRead));

  // Eight device blocks to one of the format's.
  if (!co_await readBlocks(block, 0, kBlock / 512, buffer)) {
    co_return described;
  }

  if (memcmp(at, "DTOPFS\0\0", 8) != 0) {
    co_return described;
  }

  size_t length = 0;
  while ((length < 64) && at[40 + length]) {
    ++length;
  }

  std::string label(reinterpret_cast<const char *>(at + 40), length);

  for (unsigned slot = 0; slot < kSlots; ++slot) {
    if (!co_await readBlocks(block, (1 + slot) * (kBlock / 512), kBlock / 512, buffer)) {
      co_return described;
    }

    uint64_t generation = 0;
    for (unsigned byte = 0; byte < 8; ++byte) {
      generation |= static_cast<uint64_t>(at[byte]) << (8 * byte);
    }

    if (generation > described.generation) {
      described.generation = generation;
    }
  }

  described.label = std::move(label);
  co_return described;
}

// Creating, writing, growing and removing, which is the whole of what a writable volume is for.
//
// Against /Volumes/Data, because /Desktop is the system's own install and is mounted read-only
// -- and the last part of this checks that it really is, at the layer that cannot be talked round.
static desktop::base::Task writableCaller(desktop::base::Executor &executor,
                                          desktop::rpc::Vfs::Client &vfs, int &failures) {
  // Two clusters and a bit at this volume's cluster size, so that the chain is walked rather than
  // being one extent, and enough pages that a write covers more than one fault run.
  constexpr uint64_t kWritten = 100000;
  constexpr const char *kName = "written.txt";
  constexpr const char *kDirectory = "made";

  auto got = co_await vfs.rootRequest().send();
  if (!got.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client rootTransport(executor, got.handles.root,
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  rootTransport.start();

  auto data = co_await desktop::vfs::openPath(executor, root, kDataRoot, got.results().getDevice());
  if (!data.ok() || !data.directory.isValid()) {
    debugf("  walking to %s failed with %ld.\n", kDataRoot, static_cast<long>(data.status));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client dataTransport(executor, data.directory,
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client writable(dataTransport);
  dataTransport.start();

  // A leftover from a previous boot, since the image is not remade between them. Its absence is the
  // ordinary case and its presence is not a failure.
  auto stale = writable.removeRequest();
  stale.setName(kName);
  (void)co_await stale.send();

  auto createRequest = writable.createRequest();
  createRequest.setName(kName);
  createRequest.setDirectory(false);

  auto created = co_await createRequest.send();
  if (!created.ok()) {
    debugf("  creating %s failed with %ld.\n", kName, static_cast<long>(created.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client fileTransport(executor, created.handles.file,
                                           desktop::rpc::File::kInterfaceId);
  desktop::rpc::File::Client file(fileTransport);
  fileTransport.start();

  // Given a length before it is written to, which is what finds room on the volume for it. Growing
  // it grows its pages, so the mapping has to come after.
  auto sizeRequest = file.setSizeRequest();
  sizeRequest.setSize(kWritten);

  auto sized = co_await sizeRequest.send();
  if (!sized.ok() || (sized.results().getSize() != kWritten)) {
    debugf("  setting the size of %s failed with %ld.\n", kName, static_cast<long>(sized.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto mapped = co_await mapFile(file, true);
  if (!mapped.ok() || (mapped.size != kWritten)) {
    debugf("  mapping %s for writing failed.\n", kName);
    ++failures;
    executor.stop();
    co_return;
  }

  // The write itself, which is memory and no message: the first touch of each page faults, and this
  // service is asked where the bytes will go before the store is allowed to land.
  auto bytes = const_cast<unsigned char *>(mapped.at);
  for (uint64_t offset = 0; offset < kWritten; ++offset) {
    bytes[offset] = writtenByte(offset);
  }

  auto flushed = co_await file.flushRequest().send();
  if (!flushed.ok()) {
    debugf("  flushing %s failed with %ld.\n", kName, static_cast<long>(flushed.status()));
    ++failures;
  }

  // What the volume says about it now, read from the disk rather than from anything held here: a
  // listing re-reads the directory, so this is the record that was written.
  auto listRequest = writable.listRequest();
  listRequest.setCursor(0);

  auto listed = co_await listRequest.send();
  uint64_t inode = 0;
  auto found = false;
  if (listed.ok()) {
    for (auto entry : listed.results().getEntries()) {
      if (!strcmp(entry.getName().cStr(), kName)) {
        found = true;
        inode = entry.getInode();
        failures += entry.getSize() != kWritten;
        failures += (entry.getKind() == ::Kind::DIRECTORY);
      }
    }
  }

  debugf("  %s is on the volume as object %llu, %s.\n", kName,
         static_cast<unsigned long long>(inode), found ? "named" : "missing");
  failures += !found || !inode;

  // And the volume itself, read as blocks rather than as files: reading it back through the file
  // system would read it out of the cache it was written into, which says nothing about whether any
  // of it reached the disk.
  //
  // The volume is found by the name it calls itself rather than by its position, because the two
  // disks are enumerated in whichever order the machine's transports report them -- and that is not
  // the same order on both machines.
  if (inode) {
    desktop::ChannelHandle volumes;
    if (openService("volumes", volumes) != desktop::SystemCallError::kSuccess) {
      ++failures;
    } else {
      desktop::base::rpc::Client volumesTransport(executor, volumes,
                                                  desktop::rpc::VolumeRegistry::kInterfaceId);
      desktop::rpc::VolumeRegistry::Client registry(volumesTransport);
      volumesTransport.start();

      auto names = co_await registry.listRequest().send();
      auto checked = false;

      if (names.ok()) {
        for (auto name : names.results().getVolumes()) {
          auto openRequest = registry.openRequest();
          openRequest.setName(name);

          auto opened = co_await openRequest.send();
          if (!opened.ok()) {
            continue;
          }

          desktop::base::rpc::Client blockTransport(executor, opened.handles.volume,
                                                    desktop::rpc::Block::kInterfaceId);
          desktop::rpc::Block::Client block(blockTransport);
          blockTransport.start();

          auto described = co_await readVolumeHead(block);
          if (!described.ok() || (described.label != kDataVolume)) {
            blockTransport.stop();
            continue;
          }

          // The generation the volume's newest checkpoint carries. The image the build wrote is
          // generation one, so anything above it is a commit this machine made -- which is what
          // says the writes above reached the volume and not only the cache they went through.
          // Nothing is overwritten in this format, so there is no block to go and look at: what
          // there is to check is that a new root was published.
          debugf("  and %s is at checkpoint %llu, having been written as 1: %s.\n", name.cStr(),
                 static_cast<unsigned long long>(described.generation),
                 (described.generation > 1) ? "committed" : "not committed");
          failures += described.generation <= 1;
          checked = true;

          blockTransport.stop();
          break;
        }
      }

      if (!checked) {
        debugf("  the data volume could not be found by name.\n");
        ++failures;
      }

      volumesTransport.stop();
    }
  }

  // Opening it again is the same pages, which is the whole of the caching model -- so this checks
  // that what was written is what a second reader sees rather than that it reached the disk.
  auto reopenRequest = writable.openRequest();
  reopenRequest.setName(kName);

  auto reopened = co_await reopenRequest.send();
  if (!reopened.ok()) {
    ++failures;
  } else {
    desktop::base::rpc::Client againTransport(executor, reopened.handles.file,
                                              desktop::rpc::File::kInterfaceId);
    desktop::rpc::File::Client again(againTransport);
    againTransport.start();

    auto reread = co_await mapFile(again);
    auto matched = reread.ok() && (reread.size == kWritten);
    uint64_t at = 0;
    while (matched && (at < kWritten)) {
      if (reread.at[at] != writtenByte(at)) {
        matched = false;
        break;
      }

      ++at;
    }

    debugf("  reading %s back through its pages matched: %s (%llu bytes, first difference at "
           "%llu).\n",
           kName, matched ? "yes" : "no", static_cast<unsigned long long>(reread.size),
           static_cast<unsigned long long>(at));
    failures += !matched;
    againTransport.stop();
  }

  // Directories, which is the same machinery over records rather than bytes.
  auto stalest = writable.removeRequest();
  stalest.setName(kDirectory);
  (void)co_await stalest.send();

  auto directoryRequest = writable.createRequest();
  directoryRequest.setName(kDirectory);
  directoryRequest.setDirectory(true);

  auto madeDirectory = co_await directoryRequest.send();
  if (!madeDirectory.ok()) {
    debugf("  creating the directory %s failed with %ld.\n", kDirectory,
           static_cast<long>(madeDirectory.status()));
    ++failures;
  } else {
    auto openRequest = writable.openDirectoryRequest();
    openRequest.setName(kDirectory);

    auto inside = co_await openRequest.send();
    if (!inside.ok()) {
      debugf("  opening the directory just made failed with %ld.\n",
             static_cast<long>(inside.status()));
      ++failures;
    } else {
      desktop::base::rpc::Client insideTransport(executor, inside.handles.directory,
                                                 desktop::rpc::Directory::kInterfaceId);
      desktop::rpc::Directory::Client held(insideTransport);
      insideTransport.start();

      // A name long enough that it cannot be eight-and-three, so that the long records are written
      // and read back rather than only the short one.
      constexpr const char *kLongName = "a name too long for eight and three.text";
      auto nestedRequest = held.createRequest();
      nestedRequest.setName(kLongName);
      nestedRequest.setDirectory(false);
      failures += !(co_await nestedRequest.send()).ok();

      auto insideList = held.listRequest();
      insideList.setCursor(0);

      auto insideListed = co_await insideList.send();
      auto named = false;
      if (insideListed.ok()) {
        for (auto entry : insideListed.results().getEntries()) {
          named = named || !strcmp(entry.getName().cStr(), kLongName);
        }
      }

      debugf("  a long name written into a new directory read back: %s.\n", named ? "yes" : "no");
      failures += !named;

      // A directory that still holds something is refused rather than emptied.
      auto refused = writable.removeRequest();
      refused.setName(kDirectory);
      auto refusedAnswer = co_await refused.send();
      debugf("  removing a directory that still holds something said %ld.\n",
             static_cast<long>(refusedAnswer.status()));
      failures += refusedAnswer.ok();

      auto nestedRemove = held.removeRequest();
      nestedRemove.setName(kLongName);
      auto nestedAnswer = co_await nestedRemove.send();
      debugf("  removing the long name said %ld.\n", static_cast<long>(nestedAnswer.status()));
      failures += !nestedAnswer.ok();

      insideTransport.stop();
    }

    auto removeDirectory = writable.removeRequest();
    removeDirectory.setName(kDirectory);
    auto directoryAnswer = co_await removeDirectory.send();
    debugf("  removing the empty directory said %ld.\n",
           static_cast<long>(directoryAnswer.status()));
    failures += !directoryAnswer.ok();
  }

  auto removeRequest = writable.removeRequest();
  removeRequest.setName(kName);
  auto removed = co_await removeRequest.send();
  debugf("  removing %s said %ld.\n", kName, static_cast<long>(removed.status()));
  failures += !removed.ok();

  // And the system volume, which none of this may touch. Three refusals at three layers: the
  // service says no to a name, the service says no to a length, and the kernel says no to a
  // writable window -- the last being the one a bug in the first two cannot get round.
  auto system =
      co_await desktop::vfs::openPath(executor, root, "/Desktop/Test", got.results().getDevice());
  if (!system.ok() || !system.directory.isValid()) {
    ++failures;
  } else {
    desktop::base::rpc::Client systemTransport(executor, system.directory,
                                               desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client protectedDirectory(systemTransport);
    systemTransport.start();

    auto refusedCreate = protectedDirectory.createRequest();
    refusedCreate.setName("nothing");
    refusedCreate.setDirectory(false);

    auto answer = co_await refusedCreate.send();
    debugf("  creating a file on the system volume said %ld.\n",
           static_cast<long>(answer.status()));
    failures += answer.ok() || (answer.status() != desktop::SystemCallError::kAccess);

    auto refusedRemove = protectedDirectory.removeRequest();
    refusedRemove.setName("Sectors.txt");
    failures += (co_await refusedRemove.send()).ok();

    auto openRequest = protectedDirectory.openRequest();
    openRequest.setName("Sectors.txt");

    auto opened = co_await openRequest.send();
    if (!opened.ok()) {
      ++failures;
    } else {
      desktop::base::rpc::Client protectedTransport(executor, opened.handles.file,
                                                    desktop::rpc::File::kInterfaceId);
      desktop::rpc::File::Client sectors(protectedTransport);
      protectedTransport.start();

      auto refusedSize = sectors.setSizeRequest();
      refusedSize.setSize(0);
      failures += (co_await refusedSize.send()).ok();

      auto refusedWindow = co_await mapFile(sectors, true);
      debugf("  a writable window onto a system file was %s.\n",
             refusedWindow.refused ? "refused" : "placed");
      failures += !refusedWindow.refused;

      protectedTransport.stop();
    }

    systemTransport.stop();
  }

  dataTransport.stop();
  fileTransport.stop();
  rootTransport.stop();
  executor.stop();
  co_return;
}

// <filesystem> and <fstream>, which user mode has because _LIBCPP_HAS_FILESYSTEM is on for it --
// see the comment on that switch in external/libcxx-user/meson.build. Nothing above reaches libc++
// this way: useWritableFiles checks the filesystem RPC and useToybox checks the POSIX calls, and
// this checks the third contract over them, which is the standard library's own.
//
// The two gaps are checked as gaps rather than skipped. A link is ENOSYS because Directory in
// services/filesystem.capnp has no operation that makes one, so the day that changes this test
// fails and says so rather than quietly continuing to describe a system that no longer exists.
static int useStandardFilesystem() {
  namespace fs = std::filesystem;
  debugf("Using the standard library's filesystem:\n");

  int failures = 0;
  auto check = [&](bool ok, const char *what, const std::error_code &code) {
    if (!ok) {
      desktop::base::logError("std::filesystem %s failed with \"%s\" (%d).", what,
                              code.message().c_str(), code.value());
      ++failures;
    }
    return ok;
  };

  // On the data volume, which is the writable one. Removed first: Data.img keeps guest writes
  // across runs, so a previous run's leftovers would otherwise be this run's starting state.
  const fs::path root = "/Volumes/Data/stdfs";
  std::error_code ec;
  fs::remove_all(root, ec);

  if (!check(fs::create_directory(root, ec) && !ec, "create_directory", ec)) {
    return failures;
  }

  // The streams, which are the larger half of what this switch controls: with it off <fstream> is
  // an empty header and a program has no std::ofstream at all.
  constexpr const char *kText = "hello filesystem";
  {
    std::ofstream out(root / "a.txt");
    out << kText << '\n';
    out.close();
    if (!out) {
      desktop::base::logError("std::ofstream did not write to %s.", (root / "a.txt").c_str());
      ++failures;
    }
  }
  {
    std::ifstream in(root / "a.txt");
    std::string line;
    std::getline(in, line);
    if (line != kText) {
      desktop::base::logError("std::ifstream read \"%s\" rather than \"%s\".", line.c_str(), kText);
      ++failures;
    }
  }

  ec.clear();
  auto size = fs::file_size(root / "a.txt", ec);
  check(!ec, "file_size", ec);
  if (size != strlen(kText) + 1) {
    desktop::base::logError("std::filesystem::file_size said %llu rather than %zu.",
                            static_cast<unsigned long long>(size), strlen(kText) + 1);
    ++failures;
  }

  ec.clear();
  auto status = fs::status(root / "a.txt", ec);
  check(!ec && (status.type() == fs::file_type::regular), "status", ec);

  // Both directions. The stored time is seconds, so a value written is read back truncated to one
  // -- which is what this compares, rather than the exact duration handed in.
  ec.clear();
  auto written = fs::last_write_time(root / "a.txt", ec);
  check(!ec, "last_write_time", ec);
  ec.clear();
  fs::last_write_time(root / "a.txt", written - std::chrono::seconds(60), ec);
  check(!ec, "last_write_time(set)", ec);
  ec.clear();
  auto again = fs::last_write_time(root / "a.txt", ec);
  if (!ec && (std::chrono::duration_cast<std::chrono::seconds>(written - again).count() != 60)) {
    desktop::base::logError("std::filesystem::last_write_time did not keep what it was given.");
    ++failures;
  }

  // current_path, which is pathconf's doing: mlibc answers _PC_PATH_MAX only because
  // tools/mlibc-overlay.py teaches it to, and libc++ reports the EINVAL rather than falling back
  // on PATH_MAX itself. absolute() fails with it, so both are checked here.
  ec.clear();
  auto previous = fs::current_path(ec);
  check(!ec && !previous.empty(), "current_path", ec);
  ec.clear();
  fs::current_path(root, ec);
  check(!ec, "current_path(set)", ec);
  ec.clear();
  auto absolute = fs::absolute("a.txt", ec);
  check(!ec && (absolute == root / "a.txt"), "absolute", ec);
  ec.clear();
  fs::current_path(previous, ec);
  check(!ec, "current_path(restore)", ec);

  ec.clear();
  fs::copy_file(root / "a.txt", root / "b.txt", ec);
  check(!ec, "copy_file", ec);
  ec.clear();
  fs::rename(root / "b.txt", root / "c.txt", ec);
  check(!ec, "rename", ec);
  ec.clear();
  fs::resize_file(root / "c.txt", 4, ec);
  if (check(!ec, "resize_file", ec) && (fs::file_size(root / "c.txt", ec) != 4)) {
    desktop::base::logError("std::filesystem::resize_file did not shorten the file to 4 bytes.");
    ++failures;
  }

  ec.clear();
  fs::create_directories(root / "x" / "y", ec);
  check(!ec, "create_directories", ec);
  ec.clear();
  fs::copy(root / "x", root / "z", fs::copy_options::recursive, ec);
  check(!ec && fs::is_directory(root / "z" / "y", ec), "copy(recursive)", ec);

  ec.clear();
  check(fs::equivalent(root / "a.txt", root / "a.txt", ec) && !ec, "equivalent", ec);
  ec.clear();
  check(fs::canonical(root / "a.txt", ec) == root / "a.txt", "canonical", ec);
  ec.clear();
  auto space = fs::space(root, ec);
  check(!ec && space.capacity && (space.free <= space.capacity), "space", ec);

  // Four names at the top: a.txt, c.txt, x and z. Six with the two y directories underneath.
  ec.clear();
  int entries = 0;
  for (fs::directory_iterator it(root, ec), end; !ec && (it != end); it.increment(ec)) {
    ++entries;
  }
  check(!ec && (entries == 4), "directory_iterator", ec);

  ec.clear();
  int nested = 0;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && (it != end); it.increment(ec)) {
    ++nested;
  }
  check(!ec && (nested == 6), "recursive_directory_iterator", ec);

  // The gaps. Both are ENOSYS from the missing Symlink and Link sysdeps, which are missing because
  // there is no RPC beneath them to call. Reading a link works and is covered by toybox's readlink.
  ec.clear();
  fs::create_symlink("a.txt", root / "link", ec);
  if (ec != std::errc::function_not_supported) {
    desktop::base::logError("std::filesystem::create_symlink answered \"%s\" (%d) rather than "
                            "ENOSYS; the sysdep may now exist.",
                            ec.message().c_str(), ec.value());
    ++failures;
  }

  ec.clear();
  fs::create_hard_link(root / "a.txt", root / "hard", ec);
  if (ec != std::errc::function_not_supported) {
    desktop::base::logError("std::filesystem::create_hard_link answered \"%s\" (%d) rather than "
                            "ENOSYS; the sysdep may now exist.",
                            ec.message().c_str(), ec.value());
    ++failures;
  }

  ec.clear();
  auto removed = fs::remove_all(root, ec);
  check(!ec && (removed == 7), "remove_all", ec);

  return failures;
}

// Writing to the one volume on this machine that allows it.
static int useWritableFiles() {
  debugf("Writing to a volume:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("vfs", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"vfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);

  transport.start();
  executor.spawn(writableCaller(executor, vfs, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

// What one Directory.watch answered, filled in by the task that asked.
struct Watched {
  bool done = false;
  desktop::SystemCallError status = desktop::SystemCallError::kSuccess;
  uint64_t count = 0;
  bool complete = false;
  std::vector<std::pair<std::string, ::ChangeKind>> changes;

  bool ok() const { return done && (status == desktop::SystemCallError::kSuccess); }
};

static desktop::base::Task watchOnce(desktop::rpc::Directory::Client &directory, uint64_t seen,
                                     Watched &into) {
  auto request = directory.watchRequest();
  request.setSeen(seen);

  auto answered = co_await request.send();
  into.status = answered.status();
  if (answered.ok()) {
    into.count = answered.results().getCount();
    into.complete = answered.results().getComplete();
    for (auto change : answered.results().getChanges()) {
      into.changes.emplace_back(change.getName().cStr(), change.getKind());
    }
  }
  into.done = true;
}

// Waits up to `microseconds` for a watch to be answered, and says whether it was.
static desktop::base::Async<bool> answeredWithin(desktop::base::Executor &executor,
                                                 const Watched &watched, uint64_t microseconds) {
  constexpr uint64_t kStep = 10000;
  auto timer = desktop::base::Timer::create();
  for (uint64_t waited = 0; !watched.done && (waited < microseconds); waited += kStep) {
    timer.set(desktop::kSystemCallTimerRelative, kStep);
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
  }
  co_return watched.done;
}

static const char *changeKindName(::ChangeKind kind) {
  switch (kind) {
  case ::ChangeKind::ADDED:
    return "added";
  case ::ChangeKind::REMOVED:
    return "removed";
  default:
    return "changed";
  }
}

// Asks for what came after `seen`, which has to be there already, and compares it with `wanted`.
// Answers the count to watch from next, or `seen` when the answer was wrong.
static desktop::base::Async<uint64_t>
expectChanges(desktop::base::Executor &executor, desktop::rpc::Directory::Client &directory,
              uint64_t seen, const std::vector<std::pair<std::string, ::ChangeKind>> &wanted,
              const char *what, int &failures) {
  Watched watched;
  executor.spawn(watchOnce(directory, seen, watched));
  if (!co_await answeredWithin(executor, watched, 2000000) || !watched.complete ||
      (watched.changes != wanted)) {
    debugf("  after %s, watching from %llu answered %s, %ld, %s:\n", what,
           static_cast<unsigned long long>(seen), watched.done ? "in time" : "nothing",
           static_cast<long>(watched.status), watched.complete ? "complete" : "incomplete");
    for (const auto &[name, kind] : watched.changes) {
      debugf("    %s %s\n", changeKindName(kind), name.c_str());
    }
    ++failures;
    co_return seen;
  }

  co_return watched.count;
}

// Hearing about changes to a directory: that a parked watch is woken by one, what each operation
// reports, that a caller who fell behind is told so, and that a removed directory says it has gone.
// See Directory.watch in services/filesystem.capnp.
static desktop::base::Task watchCaller(desktop::base::Executor &executor,
                                       desktop::rpc::Vfs::Client &vfs, int &failures) {
  constexpr const char *kPath = "/Home/watch-test";
  constexpr uint64_t kPatience = 2000000;
  using Kind = ::ChangeKind;

  auto got = co_await vfs.rootRequest().send();
  if (!got.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client rootTransport(executor, got.handles.root,
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  rootTransport.start();

  // Made once and kept: the home volume keeps its writes across boots, so what a previous run left
  // in it is cleared rather than the directory being made again.
  (void)::mkdir(kPath, 0700);
  for (const char *leftover : {"a", "a.new", "b", "gone", "twice/inside", "twice"}) {
    (void)std::remove((std::string(kPath) + "/" + leftover).c_str());
  }
  for (unsigned index = 0; index < 20; ++index) {
    (void)std::remove((std::string(kPath) + "/n" + std::to_string(index)).c_str());
  }

  auto opened = co_await desktop::vfs::openPath(executor, root, kPath, got.results().getDevice());
  if (!opened.ok() || !opened.directory.isValid()) {
    debugf("  walking to %s failed with %ld.\n", kPath, static_cast<long>(opened.status));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.directory,
                                       desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client directory(transport);
  transport.start();

  auto described = co_await directory.infoRequest().send();
  if (!described.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }
  auto seen = described.results().getChanges();

  auto create = [&](const char *name, bool isDirectory) -> desktop::base::Async<bool> {
    auto request = directory.createRequest();
    request.setName(name);
    request.setDirectory(isDirectory);
    auto made = co_await request.send();
    if (made.ok() && made.handles.file.isValid()) {
      desktop::base::handleClose(made.handles.file);
    }
    if (!made.ok()) {
      debugf("  creating %s failed with %ld.\n", name, static_cast<long>(made.status()));
      ++failures;
    }
    co_return made.ok();
  };

  auto remove = [&](const char *name) -> desktop::base::Async<bool> {
    auto request = directory.removeRequest();
    request.setName(name);
    auto removed = co_await request.send();
    if (!removed.ok()) {
      debugf("  removing %s failed with %ld.\n", name, static_cast<long>(removed.status()));
      ++failures;
    }
    co_return removed.ok();
  };

  auto timer = desktop::base::Timer::create();
  auto pause = [&]() -> desktop::base::Async<bool> {
    timer.set(desktop::kSystemCallTimerRelative, 20000);
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    co_return true;
  };

  // A watch asked for before anything happens waits for it.
  {
    Watched parked;
    executor.spawn(watchOnce(directory, seen, parked));
    (void)co_await pause();
    if (parked.done) {
      debugf("  a watch with nothing to report answered %ld.\n", static_cast<long>(parked.status));
      ++failures;
    }

    (void)co_await create("a", false);
    if (!co_await answeredWithin(executor, parked, kPatience) || !parked.ok() || !parked.complete ||
        (parked.changes != decltype(parked.changes){{"a", Kind::ADDED}})) {
      debugf("  a parked watch was not woken by a creation.\n");
      ++failures;
    } else {
      seen = parked.count;
    }
  }

  // Writing through a mapping is reported when it is written back, and giving the file a length
  // before that is the same change to the same name.
  {
    auto request = directory.openRequest();
    request.setName("a");
    auto reached = co_await request.send();
    if (!reached.ok()) {
      ++failures;
    } else {
      desktop::base::rpc::Client fileTransport(executor, reached.handles.file,
                                               desktop::rpc::File::kInterfaceId);
      desktop::rpc::File::Client file(fileTransport);
      fileTransport.start();

      auto sizeRequest = file.setSizeRequest();
      sizeRequest.setSize(16);
      failures += !(co_await sizeRequest.send()).ok();

      auto mapped = co_await mapFile(file, true);
      if (mapped.ok()) {
        memcpy(const_cast<unsigned char *>(mapped.at), "written by watch", 16);
      } else {
        ++failures;
      }
      failures += !(co_await file.flushRequest().send()).ok();
      fileTransport.stop();
    }

    seen = co_await expectChanges(executor, directory, seen, {{"a", Kind::CHANGED}},
                                  "writing a file", failures);
  }

  // Renaming onto an existing name replaces it only when asked to, and a watcher is told the name
  // changed rather than that it went.
  {
    (void)co_await create("b", false);

    auto refused = directory.renameRequest();
    refused.setName("b");
    refused.setTo("a");
    auto answer = (co_await refused.send()).status();
    if (answer != desktop::SystemCallError::kExists) {
      debugf("  renaming onto an existing name without replacing answered %ld.\n",
             static_cast<long>(answer));
      ++failures;
    }

    auto replacing = directory.renameRequest();
    replacing.setName("b");
    replacing.setTo("a");
    replacing.setReplace(true);
    answer = (co_await replacing.send()).status();
    if (answer != desktop::SystemCallError::kSuccess) {
      debugf("  renaming over an existing name answered %ld.\n", static_cast<long>(answer));
      ++failures;
    }

    seen = co_await expectChanges(executor, directory, seen,
                                  {{"b", Kind::ADDED}, {"b", Kind::REMOVED}, {"a", Kind::CHANGED}},
                                  "replacing", failures);
  }

  // The same through the C library, which is the save pattern editors and the settings library
  // use: a close writes the file back, and rename() replaces in one request.
  {
    {
      std::ofstream replacement(std::string(kPath) + "/a.new");
      replacement << "replacement";
    }
    if (::rename((std::string(kPath) + "/a.new").c_str(), (std::string(kPath) + "/a").c_str())) {
      debugf("  rename() over an existing file failed with %d.\n", errno);
      ++failures;
    }

    seen = co_await expectChanges(executor, directory, seen,
                                  {{"a.new", Kind::ADDED},
                                   {"a.new", Kind::CHANGED},
                                   {"a.new", Kind::REMOVED},
                                   {"a", Kind::CHANGED}},
                                  "rename()", failures);

    std::ifstream replaced(std::string(kPath) + "/a");
    std::string contents;
    std::getline(replaced, contents);
    if (contents != "replacement") {
      debugf("  the replaced file holds \"%s\".\n", contents.c_str());
      ++failures;
    }
  }

  if (co_await remove("a")) {
    seen = co_await expectChanges(executor, directory, seen, {{"a", Kind::REMOVED}}, "removing",
                                  failures);
  }

  // More changes than a directory remembers leave a watcher told that it missed some.
  {
    for (unsigned index = 0; index < 20; ++index) {
      auto name = "n" + std::to_string(index);
      (void)co_await create(name.c_str(), false);
      (void)co_await remove(name.c_str());
    }

    Watched behind;
    executor.spawn(watchOnce(directory, seen, behind));
    if (!co_await answeredWithin(executor, behind, kPatience) || !behind.ok() || behind.complete ||
        (behind.count != seen + 40)) {
      debugf("  a watcher 40 changes behind was answered %ld, %s, at %llu.\n",
             static_cast<long>(behind.status), behind.complete ? "complete" : "incomplete",
             static_cast<unsigned long long>(behind.count));
      ++failures;
    }
    seen = behind.count;

    // And a count the directory never gave out is answered at once, and as incomplete.
    Watched ahead;
    executor.spawn(watchOnce(directory, seen + 100, ahead));
    if (!co_await answeredWithin(executor, ahead, kPatience) || !ahead.ok() || ahead.complete ||
        (ahead.count != seen)) {
      debugf("  a watcher ahead of the directory was not told so.\n");
      ++failures;
    }
  }

  // Two opens of one directory at once are still one directory: a change through either channel
  // is listed and reported through the other.
  if (co_await create("twice", true)) {
    desktop::ChannelHandle opened[2];
    auto openTwice = [&](unsigned which) -> desktop::base::Task {
      auto request = directory.openDirectoryRequest();
      request.setName("twice");
      auto reached = co_await request.send();
      if (reached.ok()) {
        opened[which] = reached.handles.directory;
      }
    };
    executor.spawn(openTwice(0));
    executor.spawn(openTwice(1));
    for (unsigned waited = 0; (!opened[0].isValid() || !opened[1].isValid()) && (waited < 200);
         ++waited) {
      (void)co_await pause();
    }

    if (!opened[0].isValid() || !opened[1].isValid()) {
      debugf("  opening a directory twice at once did not answer.\n");
      ++failures;
    } else {
      desktop::base::rpc::Client firstTransport(executor, opened[0],
                                                desktop::rpc::Directory::kInterfaceId);
      desktop::rpc::Directory::Client first(firstTransport);
      firstTransport.start();
      desktop::base::rpc::Client secondTransport(executor, opened[1],
                                                 desktop::rpc::Directory::kInterfaceId);
      desktop::rpc::Directory::Client second(secondTransport);
      secondTransport.start();

      auto counted = co_await second.infoRequest().send();
      Watched other;
      executor.spawn(watchOnce(second, counted.ok() ? counted.results().getChanges() : 0, other));

      auto made = first.createRequest();
      made.setName("inside");
      made.setDirectory(false);
      auto answered = co_await made.send();
      if (answered.ok() && answered.handles.file.isValid()) {
        desktop::base::handleClose(answered.handles.file);
      }

      if (!co_await answeredWithin(executor, other, kPatience) || !other.ok() ||
          (other.changes != decltype(other.changes){{"inside", Kind::ADDED}})) {
        debugf("  a change through one channel to a directory was not reported through another "
               "opened at the same time.\n");
        ++failures;
      }

      auto listRequest = second.listRequest();
      listRequest.setCursor(0);
      auto listed = co_await listRequest.send();
      auto found = false;
      if (listed.ok()) {
        for (auto entry : listed.results().getEntries()) {
          found = found || (std::string(entry.getName().cStr()) == "inside");
        }
      }
      if (!found) {
        debugf("  a file made through one channel was not listed through another.\n");
        ++failures;
      }

      auto removed = first.removeRequest();
      removed.setName("inside");
      (void)co_await removed.send();
      firstTransport.stop();
      secondTransport.stop();
      desktop::base::handleClose(opened[0]);
      desktop::base::handleClose(opened[1]);
    }
    (void)co_await remove("twice");
  }

  // A directory that is removed while watched says so.
  if (co_await create("gone", true)) {
    auto request = directory.openDirectoryRequest();
    request.setName("gone");
    auto reached = co_await request.send();
    if (!reached.ok()) {
      ++failures;
    } else {
      desktop::base::rpc::Client goneTransport(executor, reached.handles.directory,
                                               desktop::rpc::Directory::kInterfaceId);
      desktop::rpc::Directory::Client gone(goneTransport);
      goneTransport.start();

      auto goneCount = co_await gone.infoRequest().send();
      Watched removed;
      executor.spawn(
          watchOnce(gone, goneCount.ok() ? goneCount.results().getChanges() : 0, removed));
      (void)co_await pause();
      (void)co_await remove("gone");
      if (!co_await answeredWithin(executor, removed, kPatience) ||
          (removed.status != desktop::SystemCallError::kNotFound)) {
        debugf("  watching a removed directory answered %ld.\n", static_cast<long>(removed.status));
        ++failures;
      }
      goneTransport.stop();
    }
  }

  transport.stop();
  rootTransport.stop();
  executor.stop();
}

static int watchesDirectories() {
  debugf("Watching a directory:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("vfs", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"vfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);

  transport.start();
  executor.spawn(watchCaller(executor, vfs, failures));
  executor.run();

  transport.stop();
  desktop::base::handleClose(channel);
  return failures;
}

// Following a path whose directories do not exist yet, through each way the file at its end can
// change. The watch settles, so each step below is expected to produce exactly one call.
static desktop::base::Task followCaller(desktop::base::Executor &executor, int &failures) {
  const std::string top = "/Home/follow-test";
  const std::string parent = top + "/a/b";
  const std::string leaf = parent + "/leaf.toml";

  // Left by an earlier boot, since the home volume keeps its writes.
  for (const auto &stale : {leaf, leaf + ".new", parent + "/other.txt", parent, top + "/a", top}) {
    (void)std::remove(stale.c_str());
  }

  unsigned calls = 0;
  auto timer = desktop::base::Timer::create();
  auto sleep = [&](uint64_t microseconds) -> desktop::base::Async<bool> {
    timer.set(desktop::kSystemCallTimerRelative, microseconds);
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    co_return true;
  };

  // Waits for the count to reach `wanted`, then a little longer to see that it goes no further.
  auto expect = [&](unsigned wanted, const char *after) -> desktop::base::Async<bool> {
    for (unsigned waited = 0; (calls < wanted) && (waited < 200); ++waited) {
      (void)co_await sleep(10000);
    }
    (void)co_await sleep(300000);
    if (calls != wanted) {
      debugf("  after %s, the watch was called %u time(s), not %u.\n", after, calls, wanted);
      ++failures;
      calls = wanted;
    }
    co_return true;
  };

  auto write = [](const std::string &path, const char *text) {
    std::ofstream file(path, std::ios::trunc);
    file << text;
  };

  auto watch =
      std::make_unique<desktop::vfs::PathWatch>(executor, leaf, [&calls] { ++calls; }, 100000);

  (void)co_await expect(0, "starting with no directories");

  ::mkdir(top.c_str(), 0700);
  ::mkdir((top + "/a").c_str(), 0700);
  ::mkdir(parent.c_str(), 0700);
  (void)co_await expect(1, "making its directories");

  write(leaf, "scale = 1.5\n");
  (void)co_await expect(2, "writing the file");

  write(leaf + ".new", "scale = 1.25\n");
  if (::rename((leaf + ".new").c_str(), leaf.c_str())) {
    ++failures;
  }
  (void)co_await expect(3, "renaming a new file over it");

  write(leaf, "scale = 1.0\n");
  (void)co_await expect(4, "truncating and writing it");

  write(parent + "/other.txt", "unrelated");
  (void)co_await expect(4, "writing another file beside it");

  (void)std::remove(leaf.c_str());
  (void)co_await expect(5, "removing it");

  (void)std::remove((parent + "/other.txt").c_str());
  (void)std::remove(parent.c_str());
  (void)co_await expect(6, "removing its directory");

  ::mkdir(parent.c_str(), 0700);
  (void)co_await expect(7, "making its directory again");

  watch.reset();
  write(leaf, "scale = 2.0\n");
  (void)co_await expect(7, "destroying the watch");

  for (const auto &made : {leaf, parent, top + "/a", top}) {
    (void)std::remove(made.c_str());
  }
  executor.stop();
}

static int followsPaths() {
  debugf("Following a path:\n");

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  executor.spawn(followCaller(executor, failures));
  executor.run();
  return failures;
}

// Putting every volume onto its device, which is the middle of a clean stop.
//
// What is checked is that the namespace asks every format it mounted and that each one answers:
// the counts have to add up to the mounts the same service reports, and nothing may fail. It
// writes first so that at least one volume has something to flush, and flushes twice because a
// second flush with nothing dirty must still succeed rather than finding nothing to do and saying
// so as an error. See services/power.md.
static desktop::base::Task flushCaller(desktop::base::Executor &executor,
                                       desktop::rpc::Vfs::Client &vfs, int &failures) {
  {
    std::ofstream dirty("/Home/flush-test.txt");
    dirty << "Something for the flush to carry.\n";
  }

  auto listed = co_await vfs.mountsRequest().send();
  if (!listed.ok()) {
    debugf("  asking for the mounts failed with %ld.\n", static_cast<long>(listed.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto expected = listed.results().getMounts().size();

  for (unsigned round = 0; round < 2; ++round) {
    auto flushed = co_await vfs.flushRequest().send();
    if (!flushed.ok()) {
      debugf("  flushing failed with %ld.\n", static_cast<long>(flushed.status()));
      ++failures;
      break;
    }

    debugf("  flush %u put %u volume(s) down and failed on %u of %u mount(s).\n", round,
           flushed.results().getFlushed(), flushed.results().getFailed(), expected);

    if ((flushed.results().getFailed() != 0) || (flushed.results().getFlushed() != expected)) {
      ++failures;
      break;
    }
  }

  std::remove("/Home/flush-test.txt");
  executor.stop();
}

static int flushesEveryVolume() {
  debugf("Flushing every volume:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("vfs", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"vfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);

  transport.start();
  executor.spawn(flushCaller(executor, vfs, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

// The child of the concurrent fill test. Every file is mapped first and then touched from several
// threads released together, so that DesktopFs has fills for different files, and for different
// runs of one file, in flight at the same moment. A fill that fails is a fault that ends this
// process, which is why it is a child: the parent sees that as its exit code.
namespace {
constexpr unsigned kConcurrentFiles = 8;
constexpr unsigned kConcurrentChunk = 64 * 1024;

struct ConcurrentReader {
  const unsigned char *at = nullptr;
  size_t size = 0;
  bool backwards = false;
  std::atomic<bool> *start = nullptr;
  unsigned wrong = 0;
};

void *readConcurrently(void *argument) {
  auto &reader = *static_cast<ConcurrentReader *>(argument);
  while (!reader.start->load(std::memory_order_acquire)) {
  }

  // One thread from each end, so the two faults on a file ask for different runs of it at once.
  auto chunks = (reader.size + kConcurrentChunk - 1) / kConcurrentChunk;
  for (size_t step = 0; step < chunks; ++step) {
    auto chunk = reader.backwards ? chunks - 1 - step : step;
    auto end = std::min(reader.size, (chunk + 1) * kConcurrentChunk);
    for (auto offset = chunk * kConcurrentChunk; offset < end; ++offset) {
      reader.wrong += reader.at[offset] != expectedByte(offset);
    }
  }
  return nullptr;
}
} // namespace

static int concurrentFillsChild() {
  int failures = 0;
  std::atomic<bool> start{false};
  ConcurrentReader readers[kConcurrentFiles * 2];

  for (unsigned index = 0; index < kConcurrentFiles; ++index) {
    char path[64];
    snprintf(path, sizeof(path), "/Desktop/Test/Concurrent/%u.txt", index);
    auto descriptor = open(path, O_RDONLY);
    struct stat information = {};
    if ((descriptor < 0) || fstat(descriptor, &information) ||
        (static_cast<uint64_t>(information.st_size) != (330 + 130 * index) * 512ull)) {
      desktop::base::logError("Opening %s failed, errno %d.", path, errno);
      return 1;
    }

    auto *mapping = mmap(nullptr, information.st_size, PROT_READ, MAP_SHARED, descriptor, 0);
    close(descriptor);
    if (mapping == MAP_FAILED) {
      desktop::base::logError("Mapping %s failed, errno %d.", path, errno);
      return 1;
    }

    for (unsigned end = 0; end < 2; ++end) {
      auto &reader = readers[index * 2 + end];
      reader.at = static_cast<const unsigned char *>(mapping);
      reader.size = static_cast<size_t>(information.st_size);
      reader.backwards = end;
      reader.start = &start;
    }
  }

  pthread_t threads[kConcurrentFiles * 2];
  for (unsigned index = 0; index < kConcurrentFiles * 2; ++index) {
    if (pthread_create(&threads[index], nullptr, readConcurrently, &readers[index])) {
      desktop::base::logError("Starting reader %u failed.", index);
      return 1;
    }
  }

  start.store(true, std::memory_order_release);
  for (unsigned index = 0; index < kConcurrentFiles * 2; ++index) {
    pthread_join(threads[index], nullptr);
    if (readers[index].wrong) {
      desktop::base::logError("Reader %u of file %u saw %u wrong bytes.", index, index / 2,
                              readers[index].wrong);
      ++failures;
    }
  }

  return failures;
}

static desktop::base::Task concurrentFillsLauncher(desktop::base::Executor &executor,
                                                   desktop::rpc::Loader::Client &loader,
                                                   int &failures) {
  auto request = loader.launchRequest();
  request.setName("TestSuite");
  auto arguments = request.initArguments(2);
  arguments.set(0, "TestSuite");
  arguments.set(1, "--concurrent-fills");

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching the reading child failed with %ld.\n",
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};
  if (auto status = co_await desktop::base::Awaitable(executor, child.handle());
      status != desktop::SystemCallError::kSuccess) {
    debugf("  waiting for the reading child failed with %ld.\n", static_cast<long>(status));
    ++failures;
    executor.stop();
    co_return;
  }

  long code = -1;
  child.tryExitCode(&code);
  debugf("  the reading child exited with %ld.\n", code);
  if (code) {
    failures += (code > 0) ? static_cast<int>(code) : 1;
  }

  executor.stop();
}

// Faults on eight cold compressed files of the system volume at once, two runs of each. DesktopFs
// serves each fill as its own coroutine, and every one of them walks the file's tree through state
// the format shares between them; see services/desktopfs/desktopformat.h.
static int readsConcurrentFills() {
  debugf("Filling pages of several compressed files at once:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(concurrentFillsLauncher(executor, loader, failures));
  executor.run();

  transport.stop();
  desktop::base::handleClose(channel);
  return failures;
}

static int useFileSystem() {
  debugf("Reading a file off the volume:\n");

  // By the name the desktopfs format's manifest declares, that being the format the system volume
  // holds. There is a service per format, matched to a volume by asking each of them -- which the
  // namespace does; this asks the one directly, because what it is checking is the reading rather
  // than the matching. FAT is read the same way against the data volume, in useWritableFiles.
  desktop::ChannelHandle channel;
  if (auto status = openService("filesystem.desktopfs", channel);
      status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"filesystem.desktopfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::FileSystem::kInterfaceId);
  desktop::rpc::FileSystem::Client fileSystem(transport);

  transport.start();
  executor.spawn(fileSystemCaller(executor, fileSystem, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

// Walks the one namespace.
//
// What is being checked is that the tree exists and that a path reaches through it into two
// mounted file systems without the caller knowing which format serves them. Every walk starts from
// a handle, so nothing here could have reached outside what it was given even if it had asked to.
static desktop::base::Task namespaceCaller(desktop::base::Executor &executor,
                                           desktop::rpc::Vfs::Client &vfs, int &failures) {
  auto got = co_await vfs.rootRequest().send();
  if (!got.ok()) {
    debugf("  asking for the root failed with %ld.\n", static_cast<long>(got.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client rootTransport(executor, got.handles.root,
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  rootTransport.start();
  auto rootDevice = got.results().getDevice();
  if (!rootDevice) {
    debugf("  the namespace root has device zero.\n");
    ++failures;
  }

  auto listRequest = root.listRequest();
  listRequest.setCursor(0);

  auto listed = co_await listRequest.send();
  if (!listed.ok()) {
    debugf("  listing the root failed with %ld.\n", static_cast<long>(listed.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  printf("Namespace root:\n");
  bool system = false;
  bool volumes = false;
  bool home = false;
  for (auto entry : listed.results().getEntries()) {
    auto kind = entry.getKind();
    printf("  %s%s\n", entry.getName().cStr(),
           (kind == ::Kind::DIRECTORY) ? "/" : ((kind == ::Kind::SYMLINK) ? "@" : ""));
    system = system || !strcmp(entry.getName().cStr(), "Desktop");
    volumes = volumes || !strcmp(entry.getName().cStr(), "Volumes");

    // A link and not a directory, which is the whole of how /Home differs from the two beside it:
    // the namespace says where user state went rather than mounting the same volume twice.
    if (!strcmp(entry.getName().cStr(), "Home")) {
      home = true;
      if (kind != ::Kind::SYMLINK) {
        debugf("  /Home is listed as kind %d rather than a link.\n", static_cast<int>(kind));
        ++failures;
      }
    }
  }

  if (!system || !volumes || !home) {
    debugf("  the root of the namespace is Desktop, Home and Volumes.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  // What the link says, which is the mount point the home volume got and the directory on it. Read
  // rather than assumed: the name comes from the volume's label through mountPointName, so this is
  // also what checks the namespace built the text from what it actually mounted.
  auto linkRequest = root.readLinkRequest();
  linkRequest.setName("Home");

  auto link = co_await linkRequest.send();
  if (!link.ok()) {
    debugf("  reading /Home as a link failed with %ld.\n", static_cast<long>(link.status()));
    ++failures;
  } else if (strcmp(link.results().getTarget().cStr(), "/Volumes/Data/Home")) {
    debugf("  /Home names %s rather than the home volume.\n", link.results().getTarget().cStr());
    ++failures;
  }

  // And that a mount point is not a link, which is the other half of the same answer.
  auto notLink = root.readLinkRequest();
  notLink.setName("Volumes");
  if ((co_await notLink.send()).status() != desktop::SystemCallError::kInvalid) {
    debugf("  /Volumes answered readLink as though it were a link.\n");
    ++failures;
  }

  // Walking through it lands on the home volume rather than staying on the namespace, which is the
  // walker following the link -- there is nothing mounted at /Home for it to cross into.
  {
    auto opened = co_await desktop::vfs::openPath(executor, root, "/Home", rootDevice);
    if (!opened.ok() || !opened.directory.isValid()) {
      debugf("  walking to /Home failed with %ld.\n", static_cast<long>(opened.status));
      ++failures;
    } else {
      if (!opened.device || (opened.device == rootDevice)) {
        debugf("  walking to /Home did not cross onto the home volume.\n");
        ++failures;
      }

      desktop::base::handleClose(opened.directory);
    }
  }

  // /Desktop is the system volume. A file on it has a pageset of its own and therefore begins at
  // offset zero, unlike an archive file, which is a window into the one archive pageset.
  struct {
    const char *path;
    bool folded;
  } const images[] = {{"/Desktop/Apps/TestSuite", false}, {"/desktop/apps/testsuite", true}};

  for (const auto &want : images) {
    auto opened = co_await desktop::vfs::openPath(executor, root, want.path, rootDevice);
    if (!opened.ok() || !opened.file.isValid()) {
      debugf("  walking to %s failed with %ld.\n", want.path, static_cast<long>(opened.status));
      ++failures;
      continue;
    }

    if (!opened.device || (opened.device == rootDevice)) {
      debugf("  walking to %s did not cross onto the system volume.\n", want.path);
      ++failures;
    }

    desktop::base::rpc::Client transport(executor, opened.file, desktop::rpc::File::kInterfaceId);
    desktop::rpc::File::Client imageFile(transport);
    transport.start();

    auto image = co_await mapFile(imageFile);
    if (!image.ok()) {
      debugf("  mapping %s failed.\n", want.path);
      ++failures;
    } else if (memcmp(image.at,
                      "\x7f"
                      "ELF",
                      4)) {
      debugf("  %s does not begin with an ELF header.\n", want.path);
      ++failures;
    } else {
      debugf("  %s is an image, reached %s.\n", want.path,
             want.folded ? "in a case nobody wrote" : "by name");

      debugf("  and begins at offset %llu in its own cache pageset.\n",
             static_cast<unsigned long long>(image.offset));
      failures += image.offset != 0;
    }

    transport.stop();
    desktop::base::handleClose(opened.file);
  }

  // /Desktop/Manifests holds no files at all -- only another directory -- so this catches a FAT
  // directory walk that mistakes "no direct files" for "no directory".
  auto nested = co_await desktop::vfs::openPath(executor, root,
                                                "/Desktop/Manifests/Packages/vfs.json", rootDevice);
  debugf("  walking to a manifest two directories down said %ld.\n",
         static_cast<long>(nested.status));
  if (!nested.ok() || !nested.file.isValid()) {
    ++failures;
  } else {
    desktop::base::handleClose(nested.file);
  }

  // The system volume is not also exposed under /Volumes. The two volumes attached by every QEMU
  // run must be present under the names they call themselves. Removable storage may add more
  // entries while this is running, so membership above that baseline is deliberately not counted.
  //
  // The two formats are told apart by nothing above this line; each was mounted by whichever
  // program claimed it.
  auto volumesOpened = co_await desktop::vfs::openPath(executor, root, "/Volumes", rootDevice);
  if (!volumesOpened.ok() || !volumesOpened.directory.isValid()) {
    debugf("  walking to /Volumes failed with %ld.\n", static_cast<long>(volumesOpened.status));
    ++failures;
    executor.stop();
    co_return;
  }
  if (volumesOpened.device != rootDevice) {
    debugf("  /Volumes does not belong to the namespace device.\n");
    ++failures;
  }

  desktop::base::rpc::Client volumesTransport(executor, volumesOpened.directory,
                                              desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client mounted(volumesTransport);
  volumesTransport.start();

  auto mountsRequest = mounted.listRequest();
  mountsRequest.setCursor(0);

  auto mounts = co_await mountsRequest.send();
  bool data = false;
  bool boot = false;
  if (mounts.ok()) {
    for (auto entry : mounts.results().getEntries()) {
      data = data || !strcmp(entry.getName().cStr(), kDataVolume);
      boot = boot || !strcmp(entry.getName().cStr(), kBootVolume);
    }
  }

  if (!mounts.ok() || (mounts.results().getEntries().size() < 2) || !data || !boot) {
    debugf("  /Volumes does not hold both permanently attached volumes.\n");
    ++failures;
  }

  // And the boot volume refuses to be written to, which is the configuration's decision rather than
  // the device's -- the disk it is on is as writable as the data volume's.
  auto bootOpened = co_await desktop::vfs::openPath(executor, root, "/Volumes/BOOT", rootDevice);
  if (!bootOpened.ok() || !bootOpened.directory.isValid()) {
    debugf("  walking to /Volumes/BOOT failed with %ld.\n", static_cast<long>(bootOpened.status));
    ++failures;
  } else {
    desktop::base::rpc::Client bootTransport(executor, bootOpened.directory,
                                             desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client bootRoot(bootTransport);
    bootTransport.start();

    auto made = bootRoot.createRequest();
    made.setName("Written.txt");
    made.setDirectory(false);

    auto refused = co_await made.send();
    debugf("  creating a file on the boot volume said %ld.\n", static_cast<long>(refused.status()));
    if (refused.ok()) {
      debugf("  the boot volume holds the running kernel and may not be written to.\n");
      ++failures;
      desktop::base::handleClose(refused.handles.file);
    }

    bootTransport.stop();
    desktop::base::handleClose(bootOpened.directory);
  }

  volumesTransport.stop();
  desktop::base::handleClose(volumesOpened.directory);

  constexpr const char *path = "/Desktop/Test/Sectors.txt";
  auto sectors = co_await desktop::vfs::openPath(executor, root, path, rootDevice);
  if (!sectors.ok() || !sectors.file.isValid()) {
    debugf("  walking to %s failed with %ld.\n", path, static_cast<long>(sectors.status));
    ++failures;
  } else {
    desktop::base::rpc::Client transport(executor, sectors.file, desktop::rpc::File::kInterfaceId);
    desktop::rpc::File::Client file(transport);
    transport.start();

    // An offset that lines up with nothing, as the file system test uses, because a walk that
    // reached the right file is only half of what this is checking.
    constexpr uint64_t kOffset = 1234;
    constexpr uint32_t kLength = 3000;

    auto through = co_await mapFile(file);
    if (!through.ok() || (through.size < kOffset + kLength)) {
      debugf("  mapping through the namespace failed.\n");
      ++failures;
    } else {
      uint32_t wrong = 0;
      for (uint32_t index = 0; index < kLength; ++index) {
        if (through.at[kOffset + index] != expectedByte(kOffset + index)) {
          ++wrong;
        }
      }

      debugf("  %s reads %u bytes, %u of them wrong.\n", path, kLength, wrong);
      if (wrong) {
        ++failures;
      }
    }

    transport.stop();
    desktop::base::handleClose(sectors.file);
  }

  // The two symbolic links beside that fixture, which are the same file reached by a name that is
  // not its own. A relative target continues from the directory the link is in and an absolute one
  // starts again from the root the walk was given, so these are two different pieces of the walker
  // and not one checked twice.
  for (const char *link : {"/Desktop/Test/Relative.txt", "/Desktop/Test/Absolute.txt"}) {
    const char *expected =
        !strcmp(link, "/Desktop/Test/Relative.txt") ? "Sectors.txt" : "/Desktop/Test/Sectors.txt";
    auto itself = co_await desktop::vfs::openPath(executor, root, link, rootDevice, false);
    if (!itself.ok() || !itself.symbolic || (itself.target != expected) || !itself.inode) {
      debugf("  a non-following walk to %s did not describe the link.\n", link);
      ++failures;
    }

    auto followed = co_await desktop::vfs::openPath(executor, root, link, rootDevice);
    if (!followed.ok() || !followed.file.isValid()) {
      debugf("  walking to %s failed with %ld.\n", link, static_cast<long>(followed.status));
      ++failures;
      continue;
    }

    desktop::base::rpc::Client linkTransport(executor, followed.file,
                                             desktop::rpc::File::kInterfaceId);
    desktop::rpc::File::Client target(linkTransport);
    linkTransport.start();

    auto measured = co_await target.infoRequest().send();
    if (!measured.ok() || (measured.results().getSize() != 600 * 512)) {
      debugf("  %s does not reach the file it names.\n", link);
      ++failures;
    } else {
      debugf("  %s reaches %llu bytes.\n", link,
             static_cast<unsigned long long>(measured.results().getSize()));
    }

    linkTransport.stop();
    desktop::base::handleClose(followed.file);
  }

  // A path shape this system does not have. The walker refuses it rather than resolving it, because
  // a directory handle is the capability and there is nothing above the root for it to mean.
  auto escaped = co_await desktop::vfs::openPath(executor, root, "/Volumes/../Desktop", rootDevice);
  debugf("  walking through \"..\" said %ld.\n", static_cast<long>(escaped.status));
  if (escaped.ok()) {
    debugf("  a walk must not resolve \"..\".\n");
    ++failures;
  }

  auto missing = co_await desktop::vfs::openPath(executor, root, "/Nothing/Here", rootDevice);
  debugf("  walking to a mount point that does not exist said %ld.\n",
         static_cast<long>(missing.status));
  if (missing.ok()) {
    ++failures;
  }

  // And a program run off the volume, through the namespace, which is where the two views of
  // /Desktop stop being two. Nothing was copied to start it: its read-execute segments are windows
  // onto the pageset the file system caches that file in, the same pageset a reader of the file
  // would be handed, and its libraries came off the volume beside it the same way.
  desktop::ChannelHandle loaderChannel;
  if (auto status = openService("loader", loaderChannel);
      status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    ++failures;
  } else {
    desktop::base::rpc::Client loaderTransport(executor, loaderChannel,
                                               desktop::rpc::Loader::kInterfaceId);
    desktop::rpc::Loader::Client loader(loaderTransport);
    loaderTransport.start();

    constexpr const char *fromVolume = "/Desktop/Apps/Hello";
    auto request = loader.launchRequest();
    request.setName(fromVolume);

    auto started = co_await request.send();
    if (!started.ok()) {
      debugf("  launching %s failed with %ld.\n", fromVolume, static_cast<long>(started.status()));
      ++failures;
    } else {
      constexpr long kHelloExitCode = 7;
      auto process = started.handles.process;

      if (auto status = co_await desktop::base::Awaitable(executor, process);
          status != desktop::SystemCallError::kSuccess) {
        debugf("  waiting for it failed with %ld.\n", static_cast<long>(status));
        ++failures;
      } else {
        long code = -1;
        desktop::base::processGetExitCode(process, &code);
        debugf("  %s ran and exited with code %ld, expecting %ld.\n", fromVolume, code,
               kHelloExitCode);
        failures += code != kHelloExitCode;
      }

      desktop::base::handleClose(process);
    }

    loaderTransport.stop();
    desktop::base::handleClose(loaderChannel);
  }

  rootTransport.stop();
  desktop::base::handleClose(got.handles.root);
  executor.stop();
  co_return;
}

static int useNamespace() {
  debugf("Walking the namespace:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("vfs", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"vfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);

  transport.start();
  executor.spawn(namespaceCaller(executor, vfs, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

// Reading a file the way a C program does, which is the whole point of everything below it.
//
// open() walks the namespace and maps what it finds; read() is a memcpy out of that mapping and
// sends no message at all; lseek() is arithmetic. mmap() of the same descriptor places the very
// pages the descriptor is reading through, because a file is a pageset and there is only one of it.
static int usePosixFiles() {
  debugf("Reading a file through the C library:\n");

  constexpr const char *kPath = "/Desktop/Test/Sectors.txt";
  constexpr uint64_t kExpectedSize = uint64_t{600} * 512;
  int failures = 0;

  struct stat described = {};
  if (stat(kPath, &described)) {
    debugf("  stat said errno %d.\n", errno);
    return 1;
  }

  debugf("  stat says %llu bytes, %s.\n", static_cast<unsigned long long>(described.st_size),
         S_ISREG(described.st_mode) ? "a regular file" : "not a regular file");
  failures +=
      (static_cast<uint64_t>(described.st_size) != kExpectedSize) || !S_ISREG(described.st_mode);

  // The C library's path to the kernel's generator. A complete 256-byte result exercises the
  // maximum getentropy() request, and two equal samples would mean a fixed or unfilled buffer.
  // Logged as errors because the PC's hardware device set has no entropy device, and this is the
  // check that says a real PC's getentropy works.
  unsigned char entropySamples[2][256] = {};
  if (getentropy(entropySamples[0], sizeof(entropySamples[0])) ||
      getentropy(entropySamples[1], sizeof(entropySamples[1]))) {
    desktop::base::logError("getentropy failed with errno %d.", errno);
    ++failures;
  } else if (!memcmp(entropySamples[0], entropySamples[1], sizeof(entropySamples[0]))) {
    desktop::base::logError("Two complete getentropy samples were identical.");
    ++failures;
  }

  // A normal stat still follows a symbolic link, while lstat and readlink stop at it. The link's
  // inode and size belong to the link rather than to the file it names, and readlink copies no
  // terminator (including when its caller offers only room for a prefix).
  constexpr const char *kRelativeLink = "/Desktop/Test/Relative.txt";
  constexpr const char *kRelativeTarget = "Sectors.txt";
  struct stat followedLink = {};
  struct stat describedLink = {};
  char target[32] = {};
  char prefix[4] = {};
  auto targetLength = readlink(kRelativeLink, target, sizeof(target));
  auto prefixLength = readlink(kRelativeLink, prefix, sizeof(prefix));
  if (stat(kRelativeLink, &followedLink) || lstat(kRelativeLink, &describedLink) ||
      !S_ISREG(followedLink.st_mode) || !S_ISLNK(describedLink.st_mode) ||
      (followedLink.st_ino != described.st_ino) || !describedLink.st_ino ||
      (describedLink.st_ino == described.st_ino) ||
      (describedLink.st_size != static_cast<off_t>(strlen(kRelativeTarget))) ||
      (targetLength != static_cast<ssize_t>(strlen(kRelativeTarget))) ||
      memcmp(target, kRelativeTarget, strlen(kRelativeTarget)) ||
      (prefixLength != static_cast<ssize_t>(sizeof(prefix))) ||
      memcmp(prefix, kRelativeTarget, sizeof(prefix))) {
    debugf("  lstat or readlink did not describe %s.\n", kRelativeLink);
    ++failures;
  }

  int linkDirectory = open("/Desktop/Test", O_RDONLY | O_DIRECTORY);
  struct stat relativeToDirectory = {};
  char absoluteTarget[32] = {};
  constexpr const char *kAbsoluteTarget = "/Desktop/Test/Sectors.txt";
  auto absoluteLength = linkDirectory < 0 ? -1
                                          : readlinkat(linkDirectory, "Absolute.txt",
                                                       absoluteTarget, sizeof(absoluteTarget));
  if ((linkDirectory < 0) ||
      fstatat(linkDirectory, "Absolute.txt", &relativeToDirectory, AT_SYMLINK_NOFOLLOW) ||
      !S_ISLNK(relativeToDirectory.st_mode) ||
      (absoluteLength != static_cast<ssize_t>(strlen(kAbsoluteTarget))) ||
      memcmp(absoluteTarget, kAbsoluteTarget, strlen(kAbsoluteTarget))) {
    debugf("  fstatat or readlinkat did not stop at Absolute.txt.\n");
    ++failures;
  }
  if (linkDirectory >= 0) {
    close(linkDirectory);
  }

  auto descriptor = open(kPath, O_RDONLY);
  if (descriptor < 0) {
    debugf("  open said errno %d.\n", errno);
    return failures + 1;
  }

  struct pollfd regular = {.fd = descriptor, .events = POLLIN | POLLOUT, .revents = 0};
  if ((poll(&regular, 1, 0) != 1) ||
      ((regular.revents & (POLLIN | POLLOUT)) != (POLLIN | POLLOUT))) {
    debugf("  immediate polling did not report a regular file ready, revents %#x.\n",
           regular.revents);
    ++failures;
  }
  if (poll(nullptr, 0, 5) != 0) {
    debugf("  a finite poll with nothing to watch did not reach its deadline.\n");
    ++failures;
  }
  struct pollfd invalid = {.fd = 10000, .events = POLLIN, .revents = 0};
  if ((poll(&invalid, 1, 0) != 1) || !(invalid.revents & POLLNVAL)) {
    debugf("  polling a closed descriptor did not report POLLNVAL.\n");
    ++failures;
  }

  // An offset and a length that line up with nothing, as everything else reading this file uses.
  constexpr off_t kOffset = 1234;
  constexpr size_t kLength = 5000;

  if (lseek(descriptor, kOffset, SEEK_SET) != kOffset) {
    debugf("  lseek said errno %d.\n", errno);
    ++failures;
  }

  std::vector<unsigned char> buffer(kLength);
  auto moved = read(descriptor, buffer.data(), buffer.size());
  if (moved != static_cast<ssize_t>(kLength)) {
    debugf("  read moved %lld, expecting %llu.\n", static_cast<long long>(moved),
           static_cast<unsigned long long>(kLength));
    ++failures;
  } else {
    uint32_t wrong = 0;
    for (size_t index = 0; index < kLength; ++index) {
      if (buffer[index] != expectedByte(static_cast<uint64_t>(kOffset) + index)) {
        ++wrong;
      }
    }

    debugf("  read %llu bytes at %lld, %u of them wrong.\n",
           static_cast<unsigned long long>(kLength), static_cast<long long>(kOffset), wrong);
    failures += wrong != 0;
  }

  // The position moved by what was read, which is what makes a second read continue rather than
  // repeat.
  auto where = lseek(descriptor, 0, SEEK_CUR);
  auto expected = static_cast<long long>(kOffset) + static_cast<long long>(kLength);
  if (static_cast<long long>(where) != expected) {
    debugf("  the position is %lld, expecting %lld.\n", static_cast<long long>(where), expected);
    ++failures;
  }

  // And the end of it, which is where a read stops rather than fails.
  if (lseek(descriptor, 0, SEEK_END) != static_cast<off_t>(kExpectedSize)) {
    ++failures;
  }

  unsigned char nothing = 0;
  if (read(descriptor, &nothing, 1)) {
    debugf("  reading past the end moved something.\n");
    ++failures;
  }

  struct stat byDescriptor = {};
  if (fstat(descriptor, &byDescriptor) ||
      (static_cast<uint64_t>(byDescriptor.st_size) != kExpectedSize) ||
      (byDescriptor.st_dev != described.st_dev) || (byDescriptor.st_ino != described.st_ino)) {
    debugf("  fstat did not agree with stat.\n");
    ++failures;
  }

  if (lseek(descriptor, 100, SEEK_SET) != 100) {
    ++failures;
  }
  auto duplicate = fcntl(descriptor, F_DUPFD, 10);
  unsigned char duplicatedByte = 0;
  if ((duplicate < 10) || (read(duplicate, &duplicatedByte, 1) != 1) ||
      (duplicatedByte != expectedByte(100)) || (lseek(descriptor, 0, SEEK_CUR) != 101)) {
    debugf("  F_DUPFD did not share the open file position.\n");
    ++failures;
  }
  if (duplicate >= 0) {
    close(duplicate);
  }

  // The same file mapped, which is the same pages the reads above came out of. A shared mapping is
  // a window onto the cache itself, so what it shows is what the file holds.
  auto *mapped = static_cast<const unsigned char *>(
      mmap(nullptr, kExpectedSize, PROT_READ, MAP_SHARED, descriptor, 0));
  if (mapped == MAP_FAILED) {
    debugf("  mmap said errno %d.\n", errno);
    ++failures;
  } else {
    uint32_t wrong = 0;
    for (uint64_t index = 0; index < kExpectedSize; ++index) {
      if (mapped[index] != expectedByte(index)) {
        ++wrong;
      }
    }

    debugf("  mmap of the whole file reads %llu bytes, %u of them wrong.\n",
           static_cast<unsigned long long>(kExpectedSize), wrong);
    failures += wrong != 0;
    munmap(const_cast<unsigned char *>(mapped), kExpectedSize);
  }

  if (close(descriptor)) {
    debugf("  close said errno %d.\n", errno);
    ++failures;
  }

  // And a directory, which opens but is not something a program may read bytes out of.
  //
  // It used to be refused outright with EISDIR. That is not what POSIX says, and it disagreed with
  // openat(), which a directory walk uses to descend -- toybox's ls reaches a single directory
  // named on the command line through open() and everything below it through openat(), so the two
  // have to mean the same thing. EISDIR is now what reading one says.
  int directory = open("/Desktop/Test", O_RDONLY);
  if (directory < 0) {
    debugf("  opening a directory said errno %d.\n", errno);
    ++failures;
  } else {
    char ignored = 0;
    if ((read(directory, &ignored, 1) >= 0) || (errno != EISDIR)) {
      debugf("  reading a directory should have said EISDIR.\n");
      ++failures;
    }

    if (close(directory)) {
      debugf("  closing a directory said errno %d.\n", errno);
      ++failures;
    }
  }

  // An inode only identifies something within one file system. The namespace makes "/Volumes" up
  // and the FAT volume holds "/Desktop"; both deliberately use inode 2, so their different nonzero
  // devices are what stop these two roots comparing equal.
  struct stat namespaceRoot = {};
  struct stat namespaceVolumes = {};
  struct stat volumeRoot = {};
  if (stat("/", &namespaceRoot) || stat("/Volumes", &namespaceVolumes) ||
      stat("/Desktop", &volumeRoot)) {
    debugf("  stat of a root said errno %d.\n", errno);
    ++failures;
  } else if (!namespaceRoot.st_ino || !namespaceVolumes.st_ino || !volumeRoot.st_ino) {
    debugf("  a root reported inode zero, which every other file also reports.\n");
    ++failures;
  } else if (!namespaceRoot.st_dev || !namespaceVolumes.st_dev || !volumeRoot.st_dev) {
    debugf("  a root reported device zero.\n");
    ++failures;
  } else if ((namespaceRoot.st_dev != namespaceVolumes.st_dev) ||
             (namespaceVolumes.st_dev == volumeRoot.st_dev)) {
    debugf("  the namespace and the system volume share device %llu.\n",
           static_cast<unsigned long long>(volumeRoot.st_dev));
    ++failures;
  } else if (namespaceVolumes.st_ino != volumeRoot.st_ino) {
    debugf("  the regression fixture no longer has equal cross-device inodes.\n");
    ++failures;
  }

  struct stat volumeDirectory = {};
  if (stat("/Desktop/Test", &volumeDirectory) || (volumeDirectory.st_dev != volumeRoot.st_dev) ||
      (described.st_dev != volumeRoot.st_dev)) {
    debugf("  objects below one mount did not retain its device.\n");
    ++failures;
  }

  // /Home and what it names are one place, which is what a link means and what makes writing
  // through either of them the same file. The (device, inode) pair is the identity stat() reports,
  // and it is the pair zsh compares to decide whether it is standing in $HOME.
  struct stat throughLink = {};
  struct stat throughVolume = {};
  const std::string homeOnVolume = std::string(kDataRoot) + "/Home";
  if (stat("/Home", &throughLink) || stat(homeOnVolume.c_str(), &throughVolume)) {
    debugf("  stat of the home directory said errno %d.\n", errno);
    ++failures;
  } else if ((throughLink.st_dev != throughVolume.st_dev) ||
             (throughLink.st_ino != throughVolume.st_ino)) {
    debugf("  /Home and %s are not the same directory.\n", homeOnVolume.c_str());
    ++failures;
  } else if (throughLink.st_dev == namespaceRoot.st_dev) {
    debugf("  /Home stayed on the namespace rather than crossing onto a volume.\n");
    ++failures;
  }

  // Stopping at /Home sees the namespace's link rather than the directory on the data volume. It
  // is the synthetic link shown by a listing of /, while the two stat() calls above still agree on
  // the directory it names.
  struct stat homeLink = {};
  char homeTarget[64] = {};
  auto homeTargetLength = readlink("/Home", homeTarget, sizeof(homeTarget));
  if (lstat("/Home", &homeLink) || !S_ISLNK(homeLink.st_mode) || !homeLink.st_ino ||
      (homeLink.st_dev != namespaceRoot.st_dev) ||
      (homeTargetLength != static_cast<ssize_t>(homeOnVolume.size())) ||
      memcmp(homeTarget, homeOnVolume.data(), homeOnVolume.size())) {
    debugf("  /Home is not visible as the namespace's symbolic link.\n");
    ++failures;
  }

  // A path written so that it names a directory -- one ending in a slash, in "." or in ".." --
  // resolves as if a "." were appended, so its last component is never the link. Not following is
  // about the name the caller wrote, and neither of these ends in one.
  //
  // This is what `ls -la` in the home directory depends on: it lstat()s "." to decide whether the
  // argument is a directory to descend into, and a "." that answered as a symbolic link left it
  // listing a single entry named "." instead of the files.
  struct stat anchored[2] = {};
  if (lstat("/Home/", &anchored[0]) || lstat("/Home/.", &anchored[1])) {
    debugf("  lstat of the home directory by name said errno %d.\n", errno);
    ++failures;
  } else {
    for (const auto &named : anchored) {
      if (!S_ISDIR(named.st_mode) || (named.st_ino != throughLink.st_ino) ||
          (named.st_dev != throughLink.st_dev)) {
        debugf("  a home directory named as a directory answered as the link.\n");
        ++failures;
      }
    }
  }

  // The same question asked the way toybox's directory walk asks it, from inside the directory the
  // link names. readlink() reads the name rather than the walk, so it stops seeing a link too.
  char here[256] = {};
  char notALink[64] = {};
  struct stat dot = {};
  if (!getcwd(here, sizeof(here)) || chdir("/Home")) {
    debugf("  standing in /Home said errno %d.\n", errno);
    ++failures;
  } else {
    if (fstatat(AT_FDCWD, ".", &dot, AT_SYMLINK_NOFOLLOW) || !S_ISDIR(dot.st_mode) ||
        (dot.st_ino != throughLink.st_ino) || (dot.st_dev != throughLink.st_dev)) {
      debugf("  \".\" in the home directory did not answer as the directory.\n");
      ++failures;
    }
    if ((readlink("/Home/.", notALink, sizeof(notALink)) >= 0) || (errno != EINVAL)) {
      debugf("  readlink of /Home/. did not refuse a name that is not a link.\n");
      ++failures;
    }
    if (chdir(here)) {
      debugf("  returning to %s said errno %d.\n", here, errno);
      ++failures;
    }
  }

  // And that writing through one is readable through the other, which is the thing the shell is
  // about to depend on.
  const std::string wroteAt = "/Home/Written.txt";
  const std::string readAt = homeOnVolume + "/Written.txt";
  int wrote = open(wroteAt.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (wrote < 0) {
    debugf("  creating %s said errno %d.\n", wroteAt.c_str(), errno);
    ++failures;
  } else {
    static const char kThrough[] = "through the link";
    if (write(wrote, kThrough, sizeof(kThrough) - 1) !=
        static_cast<ssize_t>(sizeof(kThrough) - 1)) {
      debugf("  writing through /Home said errno %d.\n", errno);
      ++failures;
    }

    close(wrote);

    char back[sizeof(kThrough)] = {};
    int read_back = open(readAt.c_str(), O_RDONLY);
    if (read_back < 0) {
      debugf("  opening %s said errno %d.\n", readAt.c_str(), errno);
      ++failures;
    } else {
      if ((read(read_back, back, sizeof(kThrough) - 1) !=
           static_cast<ssize_t>(sizeof(kThrough) - 1)) ||
          strcmp(back, kThrough)) {
        debugf("  what was written through /Home did not come back off the volume.\n");
        ++failures;
      }

      close(read_back);
    }

    if (unlink(wroteAt.c_str())) {
      debugf("  removing %s said errno %d.\n", wroteAt.c_str(), errno);
      ++failures;
    }
  }

  // The startup file the image seeds the home volume with, which is what gives a shell a history
  // that outlives it. Read through the link, because that is how zsh reaches it.
  struct stat startup = {};
  if (stat("/Home/.zshrc", &startup) || !startup.st_size) {
    debugf("  /Home/.zshrc is not there for a shell to read.\n");
    ++failures;
  }

  if ((open("/Nothing/Here", O_RDONLY) >= 0) || (errno != ENOENT)) {
    debugf("  opening a name nothing holds should have said ENOENT.\n");
    ++failures;
  }

  // Every directory holds "." and "..", and each names the directory it says it does: readdir
  // reports the identity stat() does, so d_ino of "." is the directory's own inode and d_ino of
  // ".." is the inode of the one above it. Both were missing entirely, so `ls -a` listed neither.
  struct stat itself = {};
  struct stat above = {};
  DIR *walked = opendir("/Desktop/Test");
  if (!walked || stat("/Desktop/Test", &itself) || stat("/Desktop", &above)) {
    debugf("  opening /Desktop/Test to walk said errno %d.\n", errno);
    ++failures;
  } else {
    auto sawDot = false;
    auto sawDotDot = false;
    while (auto *entry = readdir(walked)) {
      if (!strcmp(entry->d_name, ".")) {
        sawDot = (entry->d_type == DT_DIR) && (entry->d_ino == itself.st_ino);
      } else if (!strcmp(entry->d_name, "..")) {
        sawDotDot = (entry->d_type == DT_DIR) && (entry->d_ino == above.st_ino);
      }
    }
    if (!sawDot || !sawDotDot) {
      debugf("  readdir did not report \".\" and \"..\" as the directories they name.\n");
      ++failures;
    }
  }
  if (walked) {
    closedir(walked);
  }

  // The root is its own parent, which is what makes "/.." mean "/" and stops a walk upwards from
  // running off the top.
  struct stat root = {};
  DIR *top = opendir("/");
  if (!top || stat("/", &root)) {
    debugf("  opening / to walk said errno %d.\n", errno);
    ++failures;
  } else {
    auto rootIsItsOwnParent = false;
    while (auto *entry = readdir(top)) {
      if (!strcmp(entry->d_name, "..")) {
        rootIsItsOwnParent = (entry->d_ino == root.st_ino) && root.st_ino;
      }
    }
    if (!rootIsItsOwnParent) {
      debugf("  \"..\" in the root did not name the root.\n");
      ++failures;
    }
  }
  if (top) {
    closedir(top);
  }

  DIR *apps = opendir("/Desktop/Apps");
  bool helloFound = false;
  if (!apps) {
    debugf("  opendir said errno %d.\n", errno);
    ++failures;
  } else {
    while (auto *entry = readdir(apps)) {
      helloFound |= !strcmp(entry->d_name, "Hello") && (entry->d_type == DT_REG);
    }
    closedir(apps);
    if (!helloFound) {
      debugf("  readdir did not find Hello in /Desktop/Apps.\n");
      ++failures;
    }
  }

  if (chdir("/Desktop/Test")) {
    debugf("  chdir said errno %d.\n", errno);
    ++failures;
  } else {
    char cwd[64];
    struct stat relative = {};
    if (!getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/Desktop/Test") ||
        stat("./Sectors.txt", &relative) ||
        (static_cast<uint64_t>(relative.st_size) != kExpectedSize)) {
      debugf("  relative lookup from the current directory failed.\n");
      ++failures;
    }
    if (chdir("../Apps") || access("Hello", X_OK)) {
      debugf("  normalized .. or executable access failed with errno %d.\n", errno);
      ++failures;
    }
    if (chdir("/")) {
      ++failures;
    }
  }

  struct termios attributes = {};
  struct winsize window = {};
  if (tcgetattr(STDIN_FILENO, &attributes) || !(attributes.c_lflag & ICANON) ||
      ioctl(STDIN_FILENO, TIOCGWINSZ, &window) || !window.ws_col || !window.ws_row) {
    debugf("  the canonical terminal description is unavailable.\n");
    ++failures;
  }

  uint64_t processId = 0;
  uint64_t parentId = 0;
  if ((desktop::base::processGetIds(desktop::kCurrentProcess, &processId, &parentId) !=
       desktop::SystemCallError::kSuccess) ||
      (static_cast<uint64_t>(getpid()) != processId) ||
      (static_cast<uint64_t>(getppid()) != parentId) || !processId || !parentId) {
    debugf("  process identity does not agree between libc and the kernel.\n");
    ++failures;
  }

  return failures;
}

// Writing a file the way a C program does, which is what everything in phase 9 was for.
//
// open() with O_CREAT makes a name, write() is a memcpy into the mapping, ftruncate() sets the
// length, and mmap() of the same descriptor writes to the very pages the file is. And against
// /Desktop, every one of them is refused.
// Keeping a volume as it is, and giving it back.
//
// The data volume, because keeping one is a write and /Desktop refuses those. What is checked
// here is the bookkeeping the running system can see -- a name appears, the volume still reads, the
// name goes -- and not that the blocks a snapshot held were retained and then reclaimed, which is
// not visible from inside and is what tools/mkdesktopfs.py --check confirms afterwards.
static desktop::base::Task snapshotCaller(desktop::base::Executor &executor,
                                          desktop::rpc::FileSystem::Client &fileSystem,
                                          int &failures) {
  constexpr const char *kIdentifier = "desktopfs:44415441-0000-4000-8000-000000000001";
  constexpr unsigned kVolumesLookedAt = 8;
  constexpr const char *kKept = "before-the-writing";

  std::string source;
  for (unsigned index = 0; index < kVolumesLookedAt; ++index) {
    char name[sizeof("volume/00")];
    snprintf(name, sizeof(name), "volume/%u", index);

    auto probeRequest = fileSystem.probeRequest();
    probeRequest.setSource(name);

    auto probed = co_await probeRequest.send();
    if (probed.ok() && probed.results().getRecognised() &&
        !strcmp(probed.results().getIdentifier().cStr(), kIdentifier)) {
      source = name;
      break;
    }
  }

  if (source.empty()) {
    debugf("  no volume answers to the data identity %s.\n", kIdentifier);
    ++failures;
    executor.stop();
    co_return;
  }

  auto listing = [&]() -> desktop::base::Async<std::vector<std::string>> {
    std::vector<std::string> names;
    auto request = fileSystem.snapshotsRequest();
    request.setSource(source.c_str());

    auto answer = co_await request.send();
    if (answer.ok()) {
      for (auto name : answer.results().getNames()) {
        names.push_back(name.cStr());
      }
    }

    co_return names;
  };

  // Nothing kept to begin with, whatever earlier runs of this left behind having been forgotten.
  for (const auto &stale : co_await listing()) {
    auto request = fileSystem.forgetRequest();
    request.setSource(source.c_str());
    request.setName(stale.c_str());
    (void)co_await request.send();
  }

  auto taken = fileSystem.snapshotRequest();
  taken.setSource(source.c_str());
  taken.setName(kKept);

  auto kept = co_await taken.send();
  debugf("  keeping the volume said %ld.\n", static_cast<long>(kept.status()));
  if (!kept.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }

  auto after = co_await listing();
  debugf("  the volume is kept as %llu name(s).\n", static_cast<unsigned long long>(after.size()));
  if ((after.size() != 1) || (after[0] != kKept)) {
    debugf("  the name that was kept is not the name that comes back.\n");
    ++failures;
  }

  // The same name twice is refused rather than kept twice: a name is how one is reached.
  auto again = fileSystem.snapshotRequest();
  again.setSource(source.c_str());
  again.setName(kKept);

  auto refused = co_await again.send();
  debugf("  keeping it under the same name said %ld.\n", static_cast<long>(refused.status()));
  if (refused.ok()) {
    ++failures;
  }

  // And writing goes on working with a root being held, which is what says the allocator noticed
  // that nothing may be given back rather than handing out a block the snapshot still points at.
  std::string path = std::string(kDataRoot) + "/AfterTheSnapshot.txt";
  auto written = std::string(4096, 'k');
  auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);

  if (descriptor < 0) {
    debugf("  creating %s with a root held said errno %d.\n", path.c_str(), errno);
    ++failures;
  } else {
    auto moved = write(descriptor, written.data(), written.size());
    debugf("  writing %llu bytes with a root held moved %lld.\n",
           static_cast<unsigned long long>(written.size()), static_cast<long long>(moved));
    failures += moved != static_cast<ssize_t>(written.size());
    failures += fsync(descriptor) != 0;
    failures += close(descriptor) != 0;
    failures += unlink(path.c_str()) != 0;
  }

  // Forgetting it is what sweeps, and the volume has to still be readable afterwards.
  auto dropped = fileSystem.forgetRequest();
  dropped.setSource(source.c_str());
  dropped.setName(kKept);

  auto gone = co_await dropped.send();
  debugf("  forgetting it said %ld.\n", static_cast<long>(gone.status()));
  if (!gone.ok()) {
    ++failures;
  }

  auto left = co_await listing();
  if (!left.empty()) {
    debugf("  the volume still says it keeps %llu name(s).\n",
           static_cast<unsigned long long>(left.size()));
    ++failures;
  }

  auto missing = fileSystem.forgetRequest();
  missing.setSource(source.c_str());
  missing.setName("nothing-was-kept-as-this");

  auto declined = co_await missing.send();
  debugf("  forgetting a name nothing was kept as said %ld.\n",
         static_cast<long>(declined.status()));
  if (declined.ok()) {
    ++failures;
  }

  // And one left behind on purpose. It is what the loop at the top of this finds and forgets, so
  // the next run of this program is the one that checks a root being read off the volume rather
  // than out of what the last transaction happened to be holding -- and in between, the image the
  // build leaves behind is one a snapshot is keeping blocks in, which is what
  // tools/mkdesktopfs.py --check has to agree is not a leak.
  auto lasting = fileSystem.snapshotRequest();
  lasting.setSource(source.c_str());
  lasting.setName("kept-across-boots");

  auto stayed = co_await lasting.send();
  debugf("  keeping one to be found next time said %ld.\n", static_cast<long>(stayed.status()));
  failures += !stayed.ok();

  executor.stop();
  co_return;
}

static int useSnapshots() {
  debugf("Keeping a volume as it is:\n");

  desktop::ChannelHandle channel;
  if (auto status = openService("filesystem.desktopfs", channel);
      status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"filesystem.desktopfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::FileSystem::kInterfaceId);
  desktop::rpc::FileSystem::Client fileSystem(transport);

  transport.start();
  executor.spawn(snapshotCaller(executor, fileSystem, failures));
  executor.run();

  desktop::base::handleClose(channel);
  return failures;
}

static int usePosixWrites() {
  debugf("Writing a file through the C library:\n");

  const std::string directory = std::string(kDataRoot) + "/posix";
  const std::string path = directory + "/written";
  const std::string renamed = directory + "/renamed";
  constexpr size_t kLength = 9000;

  int failures = 0;

  // Whatever a previous boot left: the volume is not remade between them.
  unlink(path.c_str());
  unlink(renamed.c_str());
  rmdir(directory.c_str());

  if (mkdir(directory.c_str(), 0755)) {
    debugf("  mkdir said errno %d.\n", errno);
    return failures + 1;
  }

  auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY, 0644);
  if (descriptor < 0) {
    debugf("  open with O_CREAT said errno %d.\n", errno);
    rmdir(directory.c_str());
    return failures + 1;
  }

  std::vector<unsigned char> written(kLength);
  for (size_t index = 0; index < kLength; ++index) {
    written[index] = static_cast<unsigned char>((index * 17 + 3) & 0xff);
  }

  auto moved = write(descriptor, written.data(), written.size());
  if (moved != static_cast<ssize_t>(kLength)) {
    debugf("  write moved %lld of %llu, errno %d.\n", static_cast<long long>(moved),
           static_cast<unsigned long long>(kLength), errno);
    ++failures;
  }

  // A descriptor's position follows what it wrote, and the file is as long as what was written.
  if (lseek(descriptor, 0, SEEK_CUR) != static_cast<off_t>(kLength)) {
    debugf("  the position did not follow the write.\n");
    ++failures;
  }

  struct stat described = {};
  if (fstat(descriptor, &described) || (static_cast<size_t>(described.st_size) != kLength)) {
    debugf("  fstat says %llu bytes, expecting %llu.\n",
           static_cast<unsigned long long>(described.st_size),
           static_cast<unsigned long long>(kLength));
    ++failures;
  }

  failures += fsync(descriptor) != 0;

  // Explicit and descriptor-based timestamps. Nanoseconds are accepted but desktopfs stores the
  // whole second, and the open description is updated along with what a later stat() reopens.
  constexpr time_t kExplicitTime = 946684801;
  struct timespec explicitTimes[2] = {{0, UTIME_NOW}, {kExplicitTime, 123456789}};
  struct stat timed = {};
  if (futimens(descriptor, explicitTimes) || fstat(descriptor, &timed) ||
      (timed.st_mtime != kExplicitTime)) {
    debugf("  futimens did not set the descriptor's modification time, errno %d.\n", errno);
    ++failures;
  }

  failures += close(descriptor) != 0;

  if (stat(path.c_str(), &timed) || (timed.st_mtime != kExplicitTime)) {
    debugf("  an explicit modification time did not survive reopening.\n");
    ++failures;
  }

  // Relative updates, an access-only update, and both spellings of "now". Access time is not
  // recorded, so UTIME_OMIT for mtime succeeds while leaving the stored value alone.
  auto directoryDescriptor = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
  struct timespec relativeTimes[2] = {{0, UTIME_NOW}, {kExplicitTime + 1, 0}};
  struct timespec accessOnly[2] = {{0, UTIME_NOW}, {0, UTIME_OMIT}};
  if ((directoryDescriptor < 0) || utimensat(directoryDescriptor, "written", relativeTimes, 0) ||
      stat(path.c_str(), &timed) || (timed.st_mtime != kExplicitTime + 1) ||
      utimensat(directoryDescriptor, "written", accessOnly, 0)) {
    debugf("  directory-relative or omitted timestamp update failed, errno %d.\n", errno);
    ++failures;
  } else {
    struct stat unchanged = {};
    if (stat(path.c_str(), &unchanged) || (unchanged.st_mtime != timed.st_mtime)) {
      debugf("  an access-only update changed the modification time.\n");
      ++failures;
    }
  }

  auto beforeNow = time(nullptr);
  if (utimensat(AT_FDCWD, path.c_str(), nullptr, 0) || stat(path.c_str(), &timed) ||
      (timed.st_mtime < beforeNow) || (timed.st_mtime > time(nullptr))) {
    debugf("  a null timestamp array did not use the current time.\n");
    ++failures;
  }
  if (directoryDescriptor >= 0) {
    close(directoryDescriptor);
  }

  // The final namespace link is either followed to the writable Home directory or, with
  // AT_SYMLINK_NOFOLLOW, refused as immutable namespace metadata.
  struct timespec linkTimes[2] = {{0, UTIME_NOW}, {kExplicitTime + 2, 0}};
  errno = 0;
  failures += !utimensat(AT_FDCWD, "/Home", linkTimes, AT_SYMLINK_NOFOLLOW) || (errno != EROFS);
  if (utimensat(AT_FDCWD, "/Home", linkTimes, 0)) {
    debugf("  following /Home for a timestamp update said errno %d.\n", errno);
    ++failures;
  } else {
    struct stat home = {};
    failures += stat("/Home", &home) || (home.st_mtime != kExplicitTime + 2);
    // Do not leave the user's home directory carrying the test fixture's old timestamp.
    failures += utimensat(AT_FDCWD, "/Home", nullptr, 0) != 0;
  }

  // Read back through a descriptor of its own, which is the same pages: a file is its pages and
  // there is one of them however many things have it open.
  auto reader = open(path.c_str(), O_RDONLY);
  if (reader < 0) {
    debugf("  reopening said errno %d.\n", errno);
    ++failures;
  } else {
    std::vector<unsigned char> read(kLength);
    auto back = ::read(reader, read.data(), read.size());
    auto matched = back == static_cast<ssize_t>(kLength);
    for (size_t index = 0; matched && (index < kLength); ++index) {
      matched = read[index] == written[index];
    }

    debugf("  what was written reads back: %s.\n", matched ? "yes" : "no");
    failures += !matched;
    close(reader);
  }

  // Shorter, then longer again. What a file grew into reads as zeroes, which is what a length is
  // for: the pages behind it are the cache and the bytes past the old end were never written.
  constexpr size_t kShort = 100;
  if (truncate(path.c_str(), kShort)) {
    debugf("  truncate said errno %d.\n", errno);
    ++failures;
  }

  auto grown = open(path.c_str(), O_RDWR);
  if (grown < 0) {
    ++failures;
  } else {
    struct stat shorter = {};
    failures += fstat(grown, &shorter) || (static_cast<size_t>(shorter.st_size) != kShort);

    if (ftruncate(grown, kLength)) {
      debugf("  ftruncate said errno %d.\n", errno);
      ++failures;
    }

    // Through a shared writable mapping, which is the same pages the descriptor reads: a file is a
    // pageset, so there is nothing else for MAP_SHARED to mean.
    auto window = mmap(nullptr, kLength, PROT_READ | PROT_WRITE, MAP_SHARED, grown, 0);
    if (window == MAP_FAILED) {
      debugf("  mmap for writing said errno %d.\n", errno);
      ++failures;
    } else {
      auto bytes = static_cast<unsigned char *>(window);
      auto zeroed = true;
      for (size_t index = kShort; index < kLength; ++index) {
        zeroed = zeroed && !bytes[index];
      }

      debugf("  what a file grew into reads as zeroes: %s.\n", zeroed ? "yes" : "no");
      failures += !zeroed;

      bytes[kShort] = 0xc3;
      bytes[kLength - 1] = 0xd4;
      munmap(window, kLength);

      // Read through the descriptor rather than the mapping, which is the same pages either way --
      // that being the whole point. pread() is not used because this C library has no sysdep for
      // one, which is a gap of its own rather than anything about writing.
      unsigned char seen[2] = {0, 0};
      failures += lseek(grown, static_cast<off_t>(kShort), SEEK_SET) != static_cast<off_t>(kShort);
      failures += ::read(grown, &seen[0], 1) != 1;
      failures += lseek(grown, static_cast<off_t>(kLength - 1), SEEK_SET) !=
                  static_cast<off_t>(kLength - 1);
      failures += ::read(grown, &seen[1], 1) != 1;

      debugf("  a write through the mapping is a write to the file: %s.\n",
             ((seen[0] == 0xc3) && (seen[1] == 0xd4)) ? "yes" : "no");
      failures += (seen[0] != 0xc3) || (seen[1] != 0xd4);
    }

    failures += close(grown) != 0;
  }

  // Renaming, within the directory, and what it does not do.
  if (rename(path.c_str(), renamed.c_str())) {
    debugf("  rename said errno %d.\n", errno);
    ++failures;
  }

  struct stat gone = {};
  failures += !stat(path.c_str(), &gone);
  failures += stat(renamed.c_str(), &gone) != 0;

  auto across = std::string(kDataRoot) + "/elsewhere";
  errno = 0;
  failures += !rename(renamed.c_str(), across.c_str()) || (errno != EXDEV);

  // A directory that still holds something is refused, and the same call answers once it does not.
  errno = 0;
  failures += !rmdir(directory.c_str());
  failures += unlink(renamed.c_str()) != 0;
  failures += rmdir(directory.c_str()) != 0;

  // And the system volume, which none of it may touch.
  errno = 0;
  auto refused = open("/Desktop/Test/nothing", O_CREAT | O_WRONLY, 0644);
  debugf("  creating a file on the system volume said errno %d.\n", errno);
  failures += (refused >= 0) || (errno != EROFS);
  if (refused >= 0) {
    close(refused);
  }

  errno = 0;
  failures += !unlink("/Desktop/Test/Sectors.txt") || (errno != EROFS);

  errno = 0;
  failures +=
      !utimensat(AT_FDCWD, "/Desktop/Test/Sectors.txt", explicitTimes, 0) || (errno != EROFS);

  errno = 0;
  auto readOnly = open("/Desktop/Test/Sectors.txt", O_RDWR);
  debugf("  opening a system file for writing said errno %d.\n", errno);
  failures += readOnly >= 0;
  if (readOnly >= 0) {
    close(readOnly);
  }

  errno = 0;
  failures += !access("/Desktop/Test/Sectors.txt", W_OK) ? 1 : 0;

  return failures;
}

// Signals a program raises at itself, which is the whole of what raise() and kill() can mean here.
//
// The handler is where this matters: it runs on the raising thread, and a real one asks the C
// library questions of its own -- zsh's SIGWINCH handler asks for the new window size before it
// does anything else. So the check is not only that the handler ran but that it could call back
// into the descriptor table while it did.
namespace {

int SignalsSeen = 0;
int SignalDescriptorAnswer = 0;

void countSignal(int signal) {
  SignalsSeen += 1;

  // The call a terminal handler makes first, and the one that used to deadlock: the read this is
  // delivered out of holds the descriptor table, and this asks for it again.
  struct winsize window = {};
  SignalDescriptorAnswer = ioctl(0, TIOCGWINSZ, &window);
}
} // namespace

static int useSignals() {
  debugf("Raising signals at this process:\n");

  int failures = 0;

  struct sigaction counting = {};
  counting.sa_handler = countSignal;
  struct sigaction previous = {};
  if (sigaction(SIGUSR1, &counting, &previous)) {
    debugf("  sigaction said errno %d.\n", errno);
    return failures + 1;
  }

  SignalsSeen = 0;
  SignalDescriptorAnswer = -1;
  failures += raise(SIGUSR1) != 0;
  failures += SignalsSeen != 1;
  if (SignalDescriptorAnswer) {
    debugf("  the handler's ioctl said %d, errno %d.\n", SignalDescriptorAnswer, errno);
    failures += 1;
  }

  // kill() naming this process is the same delivery. Anything else has nowhere to go.
  failures += kill(getpid(), SIGUSR1) != 0;
  failures += SignalsSeen != 2;

  errno = 0;
  failures += kill(getpid() + 1000, SIGUSR1) != -1;
  failures += errno != ESRCH;

  // An ignored disposition is not a handler, and nothing runs.
  struct sigaction ignoring = {};
  ignoring.sa_handler = SIG_IGN;
  failures += sigaction(SIGUSR1, &ignoring, nullptr) != 0;
  failures += raise(SIGUSR1) != 0;
  failures += SignalsSeen != 2;

  // And a signal whose default action is to do nothing is survivable with no handler at all, which
  // is what stops a stray SIGWINCH from ending a program.
  failures += raise(SIGWINCH) != 0;

  // What sigaction reports back is what was installed, not what was asked for next.
  struct sigaction reported = {};
  failures += sigaction(SIGUSR1, &previous, &reported) != 0;
  failures += reported.sa_handler != SIG_IGN;

  return failures;
}

// The descriptor table, once descriptors 0, 1 and 2 stopped being carved out of it.
//
// This is the thing a shell's redirection is made of, and it is checked here rather than through
// the shell so that a failure says which of the two halves broke. Everything below happens to this
// program's own standard output, so the saves are taken first and put back last -- and nothing
// between them may printf, because for most of it descriptor 1 is a file.
static int usePosixDescriptors() {
  debugf("Redirecting this program's own descriptors:\n");

  const std::string directory = std::string(kDataRoot) + "/descriptors";
  const std::string path = directory + "/redirected";
  const std::string second = directory + "/reopened";
  constexpr const char *kFirst = "through descriptor one\n";
  constexpr const char *kSecond = "through descriptor two\n";

  int failures = 0;

  unlink(path.c_str());
  unlink(second.c_str());
  rmdir(directory.c_str());
  if (mkdir(directory.c_str(), 0755)) {
    debugf("  mkdir said errno %d.\n", errno);
    return failures + 1;
  }

  // Whatever stdio is holding, before the descriptor under it moves.
  fflush(nullptr);

  // Where a shell puts the original while the command runs: above 9, so that a redirection naming
  // a single digit cannot collide with one.
  auto savedOut = fcntl(1, F_DUPFD, 10);
  auto savedError = fcntl(2, F_DUPFD, 10);
  if ((savedOut < 10) || (savedError < 10)) {
    debugf("  saving descriptors 1 and 2 gave %d and %d, errno %d.\n", savedOut, savedError, errno);
    rmdir(directory.c_str());
    return failures + 1;
  }

  auto terminalBefore = isatty(1);

  auto file = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (file < 0) {
    debugf("  open said errno %d.\n", errno);
    failures += 1;
  } else if (dup2(file, 1) != 1) {
    debugf("  dup2 onto descriptor 1 said errno %d.\n", errno);
    failures += 1;
    close(file);
  } else {
    // The file is at 1 now, and the descriptor it was opened on is closed -- which is exactly what
    // zsh's redup() does once it has put the copy where the command will look.
    close(file);

    // Merging, which is what 2>&1 means: one description under two numbers, so the two share a
    // position and neither overwrites the other.
    failures += dup2(1, 2) != 2;

    failures += write(1, kFirst, strlen(kFirst)) != static_cast<ssize_t>(strlen(kFirst));
    failures += write(2, kSecond, strlen(kSecond)) != static_cast<ssize_t>(strlen(kSecond));

    auto terminalDuring = isatty(1);

    // Closing one of the three and opening again, which is the other spelling of a redirection and
    // the one that says the free-descriptor search really does start at zero.
    failures += close(1) != 0;
    auto reopened = open(second.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (reopened != 1) {
      debugf("  open after close(1) answered %d rather than 1, errno %d.\n", reopened, errno);
      failures += 1;
    }
    if (reopened >= 0) {
      close(reopened);
    }

    // And back, which is fixfds(): the shell restores what it saved and the terminal is the
    // terminal again.
    failures += dup2(savedOut, 1) != 1;
    failures += dup2(savedError, 2) != 2;
    auto terminalAfter = isatty(1);

    debugf("  descriptor 1 is a terminal before, during and after: %s, %s, %s.\n",
           terminalBefore ? "yes" : "no", terminalDuring ? "yes" : "no",
           terminalAfter ? "yes" : "no");
    failures += !terminalBefore || terminalDuring || !terminalAfter;

    // What the two descriptors wrote, in the order they wrote it and with nothing overwritten.
    std::string expected = std::string(kFirst) + kSecond;
    std::vector<char> read(expected.size() + 16, 0);
    auto back = open(path.c_str(), O_RDONLY);
    auto moved = (back < 0) ? -1 : ::read(back, read.data(), read.size());
    if (back >= 0) {
      close(back);
    }

    auto matched = (moved == static_cast<ssize_t>(expected.size())) &&
                   !memcmp(read.data(), expected.data(), expected.size());
    debugf("  both descriptors wrote to the one file, sharing its position: %s.\n",
           matched ? "yes" : "no");
    failures += !matched;
  }

  failures += close(savedOut) != 0;
  failures += close(savedError) != 0;

  // A descriptor that was closed is a bad one, whichever number it is.
  auto spare = open(path.c_str(), O_RDONLY);
  failures += spare < 0;
  if (spare >= 0) {
    failures += close(spare) != 0;
    errno = 0;
    failures += (close(spare) != -1) || (errno != EBADF);
    errno = 0;
    failures += (dup2(spare, 5) != -1) || (errno != EBADF);
  }

  // A table is not sized to whatever number a caller asks for.
  auto bounded = open(path.c_str(), O_RDONLY);
  if (bounded >= 0) {
    errno = 0;
    failures += (dup2(bounded, 1 << 24) != -1) || (errno != EBADF);
    close(bounded);
  }

  failures += unlink(path.c_str()) != 0;
  failures += unlink(second.c_str()) != 0;
  failures += rmdir(directory.c_str()) != 0;

  return failures;
}

static int useStandardLibrary() {
  std::vector<std::string> words = {"the", "quick", "brown", "fox"};
  std::sort(words.begin(), words.end());

  std::cout << "Sorted with libc++:";
  for (const auto &word : words) {
    std::cout << ' ' << word;
  }
  // '\n' rather than std::endl: cout is synced with stdio by default, so this reaches the same
  // buffer the printf below it does and the two stay in order without a flush.
  std::cout << '\n';

  // A caught reference names what was thrown rather than what it was caught by, which is the
  // question typeinfo has to answer and the one that needs every typeinfo to be unique.
  const std::exception &thrown = SortAbandoned("");
  debugf("typeid sees through the base reference: %s.\n",
         typeid(thrown) == typeid(SortAbandoned) ? "yes" : "no");

  // Complex multiplication is one of the operations the compiler lowers into a call rather than
  // instructions, and __muldc3 is compiler-rt's rather than anything the C or C++ library supplies.
  // The operands are volatile so that this is a call at run time and not a constant folded at -O3.
  volatile double real = 3.0;
  volatile double imaginary = 4.0;
  double _Complex left = __builtin_complex(real, imaginary);
  double _Complex right = __builtin_complex(1.0, 2.0);
  double _Complex product = left * right;
  debugf("Complex multiply through compiler-rt: real %g, imaginary %g.\n", __real__ product,
         __imag__ product);

  int numbers[] = {4, 2, 5, 1};
  try {
    qsort(numbers, 4, sizeof(numbers[0]), abandonCompare);
    debugf("The comparator returned, which it was not supposed to.\n");
    return 1;
  } catch (const SortAbandoned &e) {
    debugf("Caught through qsort: %s.\n", e.what());
  } catch (...) {
    debugf("Caught the wrong type through qsort.\n");
    return 1;
  }

  return 0;
}

namespace {
struct AllocatorWork {
  void **pointers;
  size_t count;
};

void *freeTransferredAllocations(void *context) {
  auto &work = *static_cast<AllocatorWork *>(context);
  for (size_t i = 0; i < work.count; ++i) {
    free(work.pointers[i]);
  }
  return malloc(4097);
}

void *churnAllocator(void *) {
  for (size_t turn = 0; turn < 2000; ++turn) {
    size_t size = 1 + ((turn * 37) % 65536);
    auto pointer = static_cast<unsigned char *>(malloc(size));
    if (!pointer) {
      return reinterpret_cast<void *>(1);
    }
    pointer[0] = static_cast<unsigned char>(turn);
    pointer[size - 1] = static_cast<unsigned char>(turn >> 8);
    free(pointer);
  }
  return nullptr;
}
} // namespace

static int useAllocator() {
  int failures = 0;
  auto report = [&failures](int before, const char *stage) {
    if (failures != before) {
      debugf("Allocator %s checks failed %d time(s).\n", stage, failures - before);
    }
  };

  int before = failures;
  void *zero = malloc(0);
  free(zero);
  zero = calloc(0, 128);
  free(zero);
  zero = realloc(nullptr, 0);
  free(zero);
  report(before, "zero-size");

  before = failures;
  auto original = static_cast<unsigned char *>(malloc(257));
  if (!original) {
    debugf("Allocator could not create the preservation test object.\n");
    return 1;
  }
  for (size_t i = 0; i < 257; ++i) {
    original[i] = static_cast<unsigned char>(i);
  }
  auto grown = static_cast<unsigned char *>(realloc(original, 32769));
  if (!grown) {
    free(original);
    debugf("Allocator could not grow an object.\n");
    return 1;
  }
  for (size_t i = 0; i < 257; ++i) {
    failures += grown[i] != static_cast<unsigned char>(i);
  }
  auto shrunk = static_cast<unsigned char *>(realloc(grown, 113));
  if (!shrunk) {
    free(grown);
    debugf("Allocator could not shrink an object.\n");
    return 1;
  }
  for (size_t i = 0; i < 113; ++i) {
    failures += shrunk[i] != static_cast<unsigned char>(i);
  }
  failures += malloc_usable_size(shrunk) < 113;
  free(shrunk);
  report(before, "reallocation");

  before = failures;
  for (size_t size = 1; size <= 32768; size = (size < 32 ? size + 1 : size * 2)) {
    void *pointer = malloc(size);
    if (!pointer || (reinterpret_cast<uintptr_t>(pointer) & 15)) {
      debugf("Allocator returned %p for %llu bytes.\n", pointer,
             static_cast<unsigned long long>(size));
      ++failures;
    }
    free(pointer);
  }
  report(before, "fundamental alignment");

  before = failures;
  for (size_t alignment = 16; alignment <= (1u << 20); alignment <<= 1) {
    void *pointer = aligned_alloc(alignment, alignment * 2);
    failures += !pointer || (reinterpret_cast<uintptr_t>(pointer) & (alignment - 1));
    free(pointer);

    pointer = nullptr;
    failures += posix_memalign(&pointer, alignment, alignment + 1) != 0;
    failures += !pointer || (reinterpret_cast<uintptr_t>(pointer) & (alignment - 1));
    free(pointer);
  }
  report(before, "extended alignment");

  before = failures;
  void *unchanged = reinterpret_cast<void *>(0x1234);
  failures += posix_memalign(&unchanged, 3, 64) != EINVAL;
  failures += unchanged != reinterpret_cast<void *>(0x1234);
  errno = 0;
  failures += aligned_alloc(3, 96) != nullptr || errno != EINVAL;
  errno = 0;
  failures += calloc(SIZE_MAX, 2) != nullptr || errno != ENOMEM;
  errno = 0;
  failures += malloc(SIZE_MAX) != nullptr || errno != ENOMEM;
  report(before, "rejection and exhaustion");

  before = failures;
  constexpr size_t kTransferred = 256;
  void *pointers[kTransferred];
  for (size_t i = 0; i < kTransferred; ++i) {
    pointers[i] = malloc(1 + i * 31);
    failures += pointers[i] == nullptr;
  }
  AllocatorWork work{pointers, kTransferred};
  pthread_t consumer;
  if (pthread_create(&consumer, nullptr, freeTransferredAllocations, &work)) {
    debugf("Allocator cross-thread consumer could not start.\n");
    return failures + 1;
  }
  void *returned = nullptr;
  pthread_join(consumer, &returned);
  failures += returned == nullptr;
  free(returned);
  report(before, "cross-thread transfer");

  before = failures;
  constexpr size_t kChurnThreads = 8;
  pthread_t churners[kChurnThreads];
  for (auto &thread : churners) {
    if (pthread_create(&thread, nullptr, churnAllocator, nullptr)) {
      debugf("Allocator churn thread could not start.\n");
      return failures + 1;
    }
  }
  for (auto &thread : churners) {
    void *result = nullptr;
    pthread_join(thread, &result);
    failures += result != nullptr;
  }
  report(before, "contention");

  before = failures;
  for (size_t turn = 0; turn < 32; ++turn) {
    pthread_t thread;
    if (pthread_create(&thread, nullptr, churnAllocator, nullptr)) {
      return failures + 1;
    }
    void *result = nullptr;
    pthread_join(thread, &result);
    failures += result != nullptr;
  }
  report(before, "thread lifecycle");

  debugf("Allocator conformance and contention checks: %s.\n", failures ? "failed" : "passed");
  return failures;
}

// Exercises futexes: the check that closes the window between losing a compare and exchange and
// parking, and the parking itself.
//
// This is the other blocking call, and the one ports are not for. A port says that something named
// by a handle is ready; this is one thread waiting for another to let go of a word, which has to
// work with no handle and nothing allocated.
//
// Nothing here is woken by another thread. What is checked is everything either side of that: the
// value check, the timeout, and the wait that really does deschedule. A wake that crosses threads
// is useThreads below, where a contended mutex produces one for real.
static int useFutexes() {
  int word = 1;

  // A word that has already changed is a wait that is over before it starts. This is the whole
  // reason the value is passed in: between losing the exchange and arriving here, the holder may
  // have let go and woken a queue this thread was not on yet. kNotReady is EAGAIN, which is 11.
  debugf("Parking on a word that changed: %ld.\n",
         static_cast<long>(desktop::base::futexWait(&word, 2, -1)));

  // Matching, but asked to wait for no time at all, which is a check rather than a wait.
  debugf("Parking with no time to wait: %ld.\n",
         static_cast<long>(desktop::base::futexWait(&word, 1, 0)));

  // Matching, with a deadline. Nobody is going to wake this, so what comes back is the deadline --
  // and the elapsed time is the evidence that the thread really was descheduled rather than told
  // no. kTimedOut is ETIMEDOUT, which is 110.
  timespec before;
  timespec after;
  clock_gettime(CLOCK_MONOTONIC, &before);
  auto parked = desktop::base::futexWait(&word, 1, 50000);
  clock_gettime(CLOCK_MONOTONIC, &after);

  auto elapsed =
      ((after.tv_sec - before.tv_sec) * 1000000ll) + ((after.tv_nsec - before.tv_nsec) / 1000ll);
  debugf("Parking for 50000 microseconds: %ld, after %lld.\n", static_cast<long>(parked),
         static_cast<long long>(elapsed));

  // Waking a word nobody is on. A waker holds the lock rather than the waiters, so how many there
  // were is not a question it can act on and none is an ordinary answer.
  debugf("Waking a word nobody is on: %ld.\n",
         static_cast<long>(desktop::base::futexWake(&word, 1)));

  // A word straddling two pages has two physical addresses and neither names the whole of it, so
  // the address has to be aligned. kAccess is EFAULT, which is 14.
  auto *misaligned = reinterpret_cast<int *>(reinterpret_cast<char *>(&word) + 1);
  debugf("Parking on an unaligned word: %ld.\n",
         static_cast<long>(desktop::base::futexWait(misaligned, 0, 0)));

  return 0;
}

// A Linux extension, which mlibc declares only under _GNU_SOURCE -- a macro the C library is
// compiled with and a program is not. Declared here rather than turning that on for programs,
// which would hand every program a surface wider than the POSIX one it is meant to see.
extern "C" pid_t gettid(void);

namespace {

// What the worker hands back, so that pthread_join is checked for the value it carries and not
// merely for returning.
constexpr long kWorkerResult = 0x5eed;

constexpr int kWorkers = 4;
constexpr int kIncrements = 10000;

// Counted up by every worker under one mutex. The total is the evidence: a lost update means the
// mutex let two threads in, and the count is large enough that four threads on four processors
// really do collide rather than happening to take turns.
struct Contended {
  pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  long counter = 0;
};

struct Handshake {
  pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
  bool arrived = false;
  pid_t id = 0;
};

// Destroyed on the way out of a thread rather than at exit, which is what says the C++ runtime's
// per-thread teardown ran: mlibc registers this through __cxa_thread_atexit_impl and calls it from
// thread_exit, after the thread function has returned and before the thread is gone.
struct Marker {
  ~Marker() { debugf("  A thread-local destructor ran on thread %d.\n", gettid()); }
};

void *countUp(void *context) {
  auto &shared = *static_cast<Contended *>(context);

  for (int i = 0; i < kIncrements; ++i) {
    pthread_mutex_lock(&shared.mutex);
    ++shared.counter;
    pthread_mutex_unlock(&shared.mutex);
  }

  return reinterpret_cast<void *>(kWorkerResult);
}

void *announce(void *context) {
  auto &handshake = *static_cast<Handshake *>(context);

  // Touched so that it is constructed, which is what registers the destructor.
  thread_local Marker marker;
  (void)marker;

  pthread_mutex_lock(&handshake.mutex);
  handshake.arrived = true;
  handshake.id = gettid();
  pthread_cond_signal(&handshake.ready);
  pthread_mutex_unlock(&handshake.mutex);

  return nullptr;
}

void *markThreadRun(void *context) {
  *static_cast<bool *>(context) = true;
  return nullptr;
}
} // namespace

#ifdef __x86_64__
// Keep all vector registers live across a blocking syscall without a C++ call boundary.
static int useExtendedState() {
  uint32_t xcr0Low, xcr0High;
  asm volatile("xgetbv" : "=a"(xcr0Low), "=d"(xcr0High) : "c"(0));
  if (xcr0Low != 7 || xcr0High != 0) {
    return 1;
  }

  std::atomic<int> failures{0};
  auto exercise = [&failures](uint64_t seed) {
    uint64_t expected[16][4], actual[16][4];
    for (unsigned reg = 0; reg != 16; ++reg) {
      for (unsigned lane = 0; lane != 4; ++lane) {
        expected[reg][lane] = seed ^ (0x102030405060708ULL * (reg * 4 + lane + 1));
      }
    }
    struct ControlState {
      uint16_t expectedCw = 0x77f, savedCw = 0, actualCw = 0, reserved = 0;
      uint32_t expectedMx = 0x3f80, savedMx = 0, actualMx = 0;
      double expectedValue = 1.25, actualValue = 0;
    } control;
    static_assert(offsetof(ControlState, expectedValue) == 24);
    int word = 0;
    for (unsigned iteration = 0; iteration != 16; ++iteration) {
      long result = kSystemCallFutexWait;
      asm volatile(
          "fnstcw 2(%[control])\n"
          "stmxcsr 12(%[control])\n"
          "fldcw 0(%[control])\n"
          "ldmxcsr 8(%[control])\n"
          "fldl 24(%[control])\n"
          ".irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
          "vmovdqu 32*\\reg(%[expected]), %%ymm\\reg\n"
          ".endr\n"
          "syscall\n"
          ".irp reg, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
          "vmovdqu %%ymm\\reg, 32*\\reg(%[actual])\n"
          ".endr\n"
          "vzeroupper\n"
          "fstpl 32(%[control])\n"
          "fnstcw 4(%[control])\n"
          "stmxcsr 16(%[control])\n"
          "fldcw 2(%[control])\n"
          "ldmxcsr 12(%[control])\n"
          : "+a"(result)
          : "D"(&word), "S"(0),
            "d"(1000), [expected] "r"(expected), [actual] "r"(actual), [control] "r"(&control)
          : "rcx", "r11", "memory", "cc", "st", "ymm0", "ymm1", "ymm2", "ymm3", "ymm4", "ymm5",
            "ymm6", "ymm7", "ymm8", "ymm9", "ymm10", "ymm11", "ymm12", "ymm13", "ymm14", "ymm15");
      if (result != static_cast<long>(desktop::SystemCallError::kTimedOut) ||
          memcmp(expected, actual, sizeof(expected)) || control.actualCw != control.expectedCw ||
          control.actualMx != control.expectedMx || control.actualValue != control.expectedValue) {
        ++failures;
      }
    }
  };
  std::thread first(exercise, 0x1122334455667788ULL);
  std::thread second(exercise, 0x8877665544332211ULL);
  exercise(0xfedcba9876543210ULL);
  first.join();
  second.join();
  return failures.load();
}
#endif

// Exercises thread creation, guard pages, TLS, and contended synchronization.
static int useThreads() {
  // Distinct identifiers matter beyond being printable: mlibc's mutexes record the identifier of
  // the thread holding them, so two threads answering the same number would each look like the
  // holder of everything the other had locked. The main thread's comes from the same kernel
  // counter as every other, rather than the constant mlibc falls back to without a sysdep for it.
  debugf("The main thread is %d.\n", gettid());

  // mlibc's default is one page. A smaller request is rounded up by PrepareStack, while zero is a
  // deliberate opt-out; both threads running proves the protected and unprotected allocation
  // paths leave a usable, correctly positioned stack above whatever guard they selected.
  constexpr size_t kPageSize = 0x1000;
  pthread_attr_t stackAttributes;
  if (auto error = pthread_attr_init(&stackAttributes)) {
    debugf("pthread_attr_init failed with %d.\n", error);
    return 1;
  }

  size_t defaultGuardSize = 0;
  if (auto error = pthread_attr_getguardsize(&stackAttributes, &defaultGuardSize);
      error || defaultGuardSize != kPageSize) {
    debugf("The default pthread guard is %zu bytes, expecting %zu (error %d).\n", defaultGuardSize,
           kPageSize, error);
    pthread_attr_destroy(&stackAttributes);
    return 1;
  }

  auto exerciseGuardSize = [&stackAttributes](size_t guardSize) {
    bool ran = false;
    pthread_t thread;
    auto error = pthread_attr_setguardsize(&stackAttributes, guardSize);
    if (!error) {
      error = pthread_create(&thread, &stackAttributes, markThreadRun, &ran);
    }
    if (!error) {
      error = pthread_join(thread, nullptr);
    }

    debugf("A thread with a requested guard of %zu bytes %s (error %d).\n", guardSize,
           ran ? "ran" : "did not run", error);
    return !error && ran;
  };

  auto guardSizesWorked = exerciseGuardSize(1) && exerciseGuardSize(0);
  pthread_attr_destroy(&stackAttributes);
  if (!guardSizesWorked) {
    return 1;
  }

  Handshake handshake;
  pthread_t announcer;
  if (auto error = pthread_create(&announcer, nullptr, announce, &handshake)) {
    debugf("pthread_create failed with %d.\n", error);
    return 1;
  }

  // Waited for under the mutex, which is where a condition variable has to be waited for: the
  // predicate and the wait have to be one step, or the signal fits between them and is missed.
  pthread_mutex_lock(&handshake.mutex);
  while (!handshake.arrived) {
    pthread_cond_wait(&handshake.ready, &handshake.mutex);
  }
  auto announced = handshake.id;
  pthread_mutex_unlock(&handshake.mutex);

  debugf("A second thread reported itself as %d, and it is %s the main thread.\n", announced,
         (announced == gettid()) ? "somehow" : "not");

  pthread_join(announcer, nullptr);

  // Four threads and one lock, on a kernel that is running them on four processors. The count is
  // what says the lock held; reaching this line at all is what says the futex woke a thread in
  // another thread's name.
  Contended shared;
  pthread_t workers[kWorkers];
  for (auto &worker : workers) {
    if (auto error = pthread_create(&worker, nullptr, countUp, &shared)) {
      debugf("pthread_create failed with %d.\n", error);
      return 1;
    }
  }

  bool returned = true;
  for (auto &worker : workers) {
    void *result = nullptr;
    pthread_join(worker, &result);
    returned = returned && (reinterpret_cast<long>(result) == kWorkerResult);
  }

  debugf("Four threads counted to %ld of an expected %d, and %s returned their value.\n",
         shared.counter, kWorkers * kIncrements, returned ? "all" : "not all");

  // A detached thread is joined by nobody and cleans itself up, so there is nothing to wait on: the
  // handshake is what says it ran, and detaching is what is being checked.
  Handshake detachedArrival;
  pthread_t detached;
  if (auto error = pthread_create(&detached, nullptr, announce, &detachedArrival)) {
    debugf("pthread_create failed with %d.\n", error);
    return 1;
  }

  debugf("Detaching a thread: %d.\n", pthread_detach(detached));

  pthread_mutex_lock(&detachedArrival.mutex);
  while (!detachedArrival.arrived) {
    pthread_cond_wait(&detachedArrival.ready, &detachedArrival.mutex);
  }
  pthread_mutex_unlock(&detachedArrival.mutex);

  // The same thing through libc++, which is what a program actually writes. std::thread is
  // pthread_create and std::mutex is a pthread mutex, so this proves the layer above rather than
  // anything new underneath -- and it is the layer that failed to run before any of this existed.
  std::mutex guard;
  long total = 0;
  std::vector<std::thread> threads;
  for (int i = 1; i <= kWorkers; ++i) {
    threads.emplace_back([&guard, &total, i] {
      std::lock_guard<std::mutex> held(guard);
      total += i;
    });
  }

  for (auto &thread : threads) {
    thread.join();
  }

  std::cout << "std::thread and std::mutex summed to " << total << ".\n";
  return 0;
}

// Exercises timers: arming one twice, what a deadline reports on a port, and the fact that a timer
// is a thing that happens once rather than a level.
//
// A timer plus a port is what gives a program a sleep and a deadline on anything it is waiting for.
// Nothing else in the interface waits for time to pass.
static int useTimers() {
  desktop::TimerHandle timer;
  desktop::PortHandle port;

  auto error = desktop::base::timerCreate(&timer);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::portCreate(&port);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Setting up for timers failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Arming one that is already armed, which is what a program does every time it puts a fresh
  // deadline on something. Both of these are answered rather than the second being refused.
  debugf("Arming a timer twice: %ld, %ld.\n",
         static_cast<long>(
             desktop::base::timerSet(timer, desktop::kSystemCallTimerRelative, 1000000, 0)),
         static_cast<long>(
             desktop::base::timerSet(timer, desktop::kSystemCallTimerRelative, 50000, 5000)));

  // Cancelling, and then finding there was nothing left to cancel. A deadline can be taken back
  // until it passes, which is what makes a timer usable as the timeout on something that finished
  // in time. kNotReady is EAGAIN, which is 11.
  debugf("Cancelling it: %ld. Again: %ld.\n", static_cast<long>(desktop::base::timerCancel(timer)),
         static_cast<long>(desktop::base::timerCancel(timer)));

  // Bound first and armed second, which is the order that matters: arming leaves the timer
  // unsignalled, so a binding made before it hears about this deadline rather than the last one.
  debugf("Binding it to a port: %ld.\n",
         static_cast<long>(desktop::base::objectWaitAsync(timer, port, 0x77, 0)));

  timespec before;
  timespec after;
  clock_gettime(CLOCK_MONOTONIC, &before);

  error = desktop::base::timerSet(timer, desktop::kSystemCallTimerRelative, 50000, 5000);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Arming the bound timer failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::PortPacket fired{};
  auto took = waitOne(port, fired, -1);
  clock_gettime(CLOCK_MONOTONIC, &after);

  auto elapsed =
      ((after.tv_sec - before.tv_sec) * 1000000ll) + ((after.tv_nsec - before.tv_nsec) / 1000ll);
  debugf("Waiting on a 50000 microsecond deadline: %ld, key %llu, after %lld.\n",
         static_cast<long>(took), static_cast<unsigned long long>(fired.key),
         static_cast<long long>(elapsed));

  // A timer becomes signalled once and stays that way, so the binding said its piece and is
  // finished. There is no second packet, and that is the difference between a deadline and a queue.
  debugf("Anything more from it: %ld.\n", static_cast<long>(waitOne(port, fired, 0)));

  // A deadline shorter than a millisecond, which is the granularity the interface has always
  // promised and the x86-64 timer used to round away. What is checked is that it is not answered
  // early: the hardware count is scaled from a calibrated cycles-per-millisecond figure, so it can
  // be a fraction of a percent short, and the timer interrupt firing before the deadline must
  // re-arm rather than signal. How long it actually took is logged rather than bounded above,
  // because everything after the interrupt -- the deferred call, the wake, the switch -- is
  // scheduling latency that varies with the machine and would make a ceiling flake.
  // A timer of its own rather than the one above, which has already fired and is still signalled:
  // binding a signalled object queues a packet there and then, and the later arming that unsignals
  // it does not take that packet back out of the port. The wait would be answered immediately by
  // the previous deadline's packet.
  constexpr int64_t kShortDeadline = 500;
  int failures = 0;

  desktop::TimerHandle shortTimer;
  if (auto made = desktop::base::timerCreate(&shortTimer);
      made != desktop::SystemCallError::kSuccess) {
    debugf("Creating a timer for a short deadline failed with %ld.\n", static_cast<long>(made));
    return 1;
  }

  if (auto bound = desktop::base::objectWaitAsync(shortTimer, port, 0x78, 0);
      bound != desktop::SystemCallError::kSuccess) {
    debugf("Binding a short deadline failed with %ld.\n", static_cast<long>(bound));
    return 1;
  }

  clock_gettime(CLOCK_MONOTONIC, &before);
  error = desktop::base::timerSet(shortTimer, desktop::kSystemCallTimerRelative, kShortDeadline, 0);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Arming a short deadline failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  took = waitOne(port, fired, -1);
  clock_gettime(CLOCK_MONOTONIC, &after);

  elapsed =
      ((after.tv_sec - before.tv_sec) * 1000000ll) + ((after.tv_nsec - before.tv_nsec) / 1000ll);

  // Both clocks count whole microseconds, so a deadline met exactly can read as one short.
  constexpr int64_t kRounding = 2;
  if ((took != desktop::SystemCallError::kSuccess) || (elapsed < (kShortDeadline - kRounding))) {
    desktop::base::logError(
        "A %lld microsecond deadline reported %ld key %llu after %lld microsecond(s).",
        static_cast<long long>(kShortDeadline), static_cast<long>(took),
        static_cast<unsigned long long>(fired.key), static_cast<long long>(elapsed));
    ++failures;
  } else {
    desktop::base::logInfo("A %lld microsecond deadline was met in %lld microsecond(s).",
                           static_cast<long long>(kShortDeadline), static_cast<long long>(elapsed));
  }

  debugf("Closing them: %ld, %ld, %ld.\n", static_cast<long>(desktop::base::handleClose(timer)),
         static_cast<long>(desktop::base::handleClose(shortTimer)),
         static_cast<long>(desktop::base::handleClose(port)));

  return failures;
}

// Exercises bindings: a source reporting on a port instead of being asked, the difference between
// what a counting source reports and what a broadcast one does, what closing a bound handle says,
// and the case that decides how signalling has to be built -- two ports each bound to the other.
static int useBindings() {
  desktop::PortHandle port;
  desktop::ChannelHandle first;
  desktop::ChannelHandle second;

  auto error = desktop::base::portCreate(&port);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::channelCreate(&first, &second);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Setting up for bindings failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // A channel counts its unread messages, so a binding on one is a level: it reports that there is
  // something there and goes on reporting for as long as there is, without ever being re-armed.
  debugf("Binding a channel to a port: %ld.\n",
         static_cast<long>(desktop::base::objectWaitAsync(first, port, 0x11, 0)));

  for (int i = 0; i < 3; ++i) {
    char message = static_cast<char>('a' + i);
    error = desktop::base::channelWrite(second, &message, sizeof(message), nullptr, 0);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("channelWrite failed with %ld.\n", static_cast<long>(error));
      return 1;
    }
  }

  // Reading until the channel says there is nothing left, being told again each time there still
  // is. What the count in a packet says is a hint, so the loop below trusts the read rather than
  // the number -- and the extra turn a level costs is the packet that says to look once more.
  int rounds = 0;
  int read = 0;
  for (;;) {
    desktop::PortPacket packet{};
    if (waitOne(port, packet, 0) != desktop::SystemCallError::kSuccess) {
      break;
    }

    ++rounds;
    debugf("  packet: type %lu, status %ld, count %llu.\n", static_cast<unsigned long>(packet.type),
           static_cast<long>(packet.status), static_cast<unsigned long long>(packet.signal.count));

    for (;;) {
      char buffer = 0;
      size_t size = sizeof(buffer);
      size_t handles = 0;
      if (desktop::base::channelRead(first, &buffer, &size, nullptr, &handles) !=
          desktop::SystemCallError::kSuccess) {
        break;
      }

      ++read;
    }
  }

  debugf("Draining a bound channel: %d messages over %d packets.\n", read, rounds);

  // Closing the handle a binding was made through ends the binding, and the last thing it does is
  // say so. Without that a waiter holding something for this key would wait for a packet nobody is
  // going to send. kCanceled is ECANCELED, which is 125.
  debugf("Closing the bound handle: %ld.\n", static_cast<long>(desktop::base::handleClose(first)));

  desktop::PortPacket farewell{};
  auto took = waitOne(port, farewell, 0);
  debugf("What it left behind: %ld, status %ld, key %llu. Anything more: %ld.\n",
         static_cast<long>(took), static_cast<long>(farewell.status),
         static_cast<unsigned long long>(farewell.key),
         static_cast<long>(waitOne(port, farewell, 0)));

  // Taking a binding back before it reports. The port is empty and nothing is bound to it now, so
  // the binding made here is one nothing has fired.
  desktop::PortHandle quiet;
  if (desktop::base::portCreate(&quiet) == desktop::SystemCallError::kSuccess) {
    debugf("Binding then cancelling: %ld, %ld. Cancelling again: %ld.\n",
           static_cast<long>(desktop::base::objectWaitAsync(second, quiet, 0x22, 0)),
           static_cast<long>(desktop::base::objectWaitCancel(second, quiet, 0x22)),
           static_cast<long>(desktop::base::objectWaitCancel(second, quiet, 0x22)));

    desktop::base::handleClose(quiet);
  }

  // Two ports, each bound to the other. A port is an object like any other, so this is a binding
  // whose delivery signals a port that has a binding of its own -- and if delivering happened where
  // the signal did, the two would be one lock taken inside another in both orders at once.
  //
  // Sending to one of them is what starts it. What comes back is bounded, because a packet already
  // on its way is not sent twice; what matters is that this returns at all.
  desktop::PortHandle left;
  desktop::PortHandle right;
  if ((desktop::base::portCreate(&left) == desktop::SystemCallError::kSuccess) &&
      (desktop::base::portCreate(&right) == desktop::SystemCallError::kSuccess)) {
    desktop::base::objectWaitAsync(left, right, 0xaa, 0);
    desktop::base::objectWaitAsync(right, left, 0xbb, 0);

    desktop::PortPacket packet{};
    packet.key = 0x99;
    packet.type = desktop::PortPacket::Type::kUser;
    debugf("Ports bound to each other -- sending: %ld.\n",
           static_cast<long>(desktop::base::portSend(left, &packet)));

    // Bounded, because each of these ports is genuinely ready for as long as the other holds a
    // packet: taking one off the left re-arms the binding that reports the right, which is still
    // not empty, so it says so again. That is a level doing exactly what it promises rather than a
    // loop the kernel is stuck in -- what is being checked here is that the call returns.
    int drained = 0;
    for (; drained < 8; ++drained) {
      desktop::PortPacket taken{};
      if (waitOne(left, taken, 0) != desktop::SystemCallError::kSuccess) {
        break;
      }
    }

    debugf("It came back, with %d packets taken off the left.\n", drained);
    desktop::base::handleClose(left);
    desktop::base::handleClose(right);
  }

  debugf("Closing the rest: %ld, %ld.\n", static_cast<long>(desktop::base::handleClose(second)),
         static_cast<long>(desktop::base::handleClose(port)));

  return 0;
}

// Waits for a process to end and reports the code it ended with.
//
// There is no call that does both. Whether a process has ended is what a binding reports, like
// anything else that becomes signalled, and the code is read afterwards -- so this is the two of
// them together, which is what a program waiting on a child actually wants.
static desktop::SystemCallError waitForProcess(desktop::ProcessHandle process, long *code,
                                               int64_t timeout) {
  desktop::PortHandle port;
  auto error = desktop::base::portCreate(&port);
  if (error != desktop::SystemCallError::kSuccess) {
    return error;
  }

  // A process that has already ended is signalled already, so the binding produces its packet at
  // once and a timeout of zero still finds it.
  error = desktop::base::objectWaitAsync(process, port, 0, 0);
  if (error == desktop::SystemCallError::kSuccess) {
    desktop::PortPacket packet{};
    error = waitOne(port, packet, timeout);
  }

  desktop::base::handleClose(port);
  if (error != desktop::SystemCallError::kSuccess) {
    return error;
  }

  return desktop::base::processGetExitCode(process, code);
}

static int createChildProcess() {
  const char name[] = "Child";
  desktop::ProcessHandle process;
  desktop::AddressSpaceHandle addressSpace;

  auto error =
      desktop::base::processCreate(name, sizeof(name) - 1, nullptr, 0, &process, &addressSpace);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("processCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created a process: handle %llu, address space handle %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(process)),
         static_cast<unsigned long long>(static_cast<uint64_t>(addressSpace)));

  desktop::ThreadHandle thread;
  error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                      reinterpret_cast<void *>(0x20000), nullptr, &thread);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("threadCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created a thread in it: handle %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(thread)));

  // The kernel refuses an entry point or a stack outside user space, which is the check that keeps
  // a bad value out of the iretq that would otherwise fault with a kernel code segment.
  desktop::ThreadHandle rejected;
  error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0xffffffff80000000),
                                      reinterpret_cast<void *>(0x20000), nullptr, &rejected);
  debugf("Creating a thread outside user space: %ld.\n", static_cast<long>(error));

  // A process handle without kCreateThread names the process and gives no way into it, and a thread
  // handle without kStart names a thread that whoever holds it cannot run. The second is what lets
  // one program prepare a thread and hand out a name for it that cannot start it.
  // The two kTransfer constants below are the same bit and are deliberately spelled with different
  // enumerations, because the handles are of different kinds. That is the shape of every check the
  // kernel makes: the bit is read against what the handle names.
  desktop::ProcessHandle inert;
  if (desktop::base::handleDuplicate(process, desktop::ProcessRights::kTransfer, &inert) ==
      desktop::SystemCallError::kSuccess) {
    desktop::ThreadHandle refused;
    debugf("Creating a thread through a handle that may not: %ld.\n",
           static_cast<long>(desktop::base::threadCreate(inert, reinterpret_cast<void *>(0x10000),
                                                         reinterpret_cast<void *>(0x20000), nullptr,
                                                         &refused)));

    desktop::base::handleClose(inert);
  }

  desktop::ThreadHandle unstartable;
  if (desktop::base::handleDuplicate(thread, desktop::ThreadRights::kTransfer, &unstartable) ==
      desktop::SystemCallError::kSuccess) {
    debugf("Starting the thread through a handle that may not: %ld.\n",
           static_cast<long>(desktop::base::threadStart(unstartable)));

    desktop::base::handleClose(unstartable);
  }

  error = desktop::base::threadStart(thread);
  debugf("Starting the thread: %ld.\n", static_cast<long>(error));

  // Starting it twice is the state check, not a second thread.
  debugf("Starting it again: %ld.\n", static_cast<long>(desktop::base::threadStart(thread)));

  debugf("Closing the child's handles: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(thread)),
         static_cast<long>(desktop::base::handleClose(process)),
         static_cast<long>(desktop::base::handleClose(addressSpace)));

  // Create and close enough processes to reuse the slots the three above just gave back. A handle
  // is a slot and a generation, and the generation is what makes a stale handle name nothing rather
  // than whatever later took its place -- so the interesting result is the same low bits with a
  // higher count in the high ones.
  desktop::ProcessHandle first;
  desktop::ProcessHandle last;
  for (int i = 0; i < 32; ++i) {
    desktop::ProcessHandle each;
    desktop::AddressSpaceHandle space;
    if (desktop::base::processCreate(name, sizeof(name) - 1, nullptr, 0, &each, &space) !=
        desktop::SystemCallError::kSuccess) {
      debugf("processCreate failed on iteration %d.\n", i);
      return 1;
    }

    if (!i) {
      first = each;
    }

    last = each;
    desktop::base::handleClose(each);
    desktop::base::handleClose(space);
  }

  debugf("Reusing handle slots: first %llu, last %llu.\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(first)),
         static_cast<unsigned long long>(static_cast<uint64_t>(last)));

  // The last handle named a process that has been closed, so it names nothing now.
  debugf("Closing it again: %ld.\n", static_cast<long>(desktop::base::handleClose(last)));

  return 0;
}

// Exercises process teardown: what a process ends with, what becomes of the threads it still had
// when it ended, and how long the record of it lasts.
//
// One thread starts at an unmapped address and faults. The fault must end the whole process,
// including the suspended threads, without requiring the Loader to construct an image.
static int exitChildProcess() {
  const char name[] = "Doomed";
  constexpr int kThreads = 4;

  desktop::ProcessHandle process;
  desktop::AddressSpaceHandle space;
  auto error = desktop::base::processCreate(name, sizeof(name) - 1, nullptr, 0, &process, &space);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("processCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Every one of them before any of them runs. A started thread faults as soon as it is scheduled
  // and that ends the process, and a process that is ending accepts no new threads -- so creating
  // and starting in one pass would be a race with the first thread rather than a test.
  desktop::ThreadHandle threads[kThreads];
  for (int i = 0; i < kThreads; ++i) {
    error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                        reinterpret_cast<void *>(0x20000), nullptr, &threads[i]);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("threadCreate failed on thread %d with %ld.\n", i, static_cast<long>(error));
      return 1;
    }
  }

  // One runs. The other three never do: they are terminated because it faulted, which is the whole
  // point -- a thread ready to run and a thread that was never started are collected by paths that
  // a thread ending itself does not reach.
  error = desktop::base::threadStart(threads[0]);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("threadStart failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created %d threads in a child and started one of them.\n", kThreads);

  // The wait really blocks: none of those threads has run yet. What wakes it is the child ending,
  // which is the first fault in ring three killing the whole process rather than one thread of it.
  long code = 0;
  error = waitForProcess(process, &code, -1);
  debugf("Waiting for it to end: %ld, exit code %ld.\n", static_cast<long>(error), code);

  // Already over, so this is satisfied without blocking and reports the same code. The handle is
  // what keeps the answer available; the process itself is gone.
  long again = 0;
  debugf("Waiting again with no timeout at all: %ld, exit code %ld.\n",
         static_cast<long>(waitForProcess(process, &again, 0)), again);

  // Nothing more can be put into a process that has ended. The suspended threads were terminated
  // along with the one that ran, so there is nothing to start, and a new thread has no process to
  // go in. Both are kInvalid, which is 22.
  desktop::ThreadHandle late;
  debugf("Starting one of its suspended threads afterwards: %ld. Creating another: %ld.\n",
         static_cast<long>(desktop::base::threadStart(threads[kThreads - 1])),
         static_cast<long>(desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                                       reinterpret_cast<void *>(0x20000), nullptr,
                                                       &late)));

  for (int i = 0; i < kThreads; ++i) {
    desktop::base::handleClose(threads[i]);
  }

  debugf("Closing the child's handles: %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(process)),
         static_cast<long>(desktop::base::handleClose(space)));

  return 0;
}

// Exercises ending a process from outside it, which is the same teardown reached by a caller that
// is not one of the threads being terminated.
static int terminateChildProcess() {
  const char name[] = "Victim";

  desktop::ProcessHandle process;
  desktop::AddressSpaceHandle space;
  auto error = desktop::base::processCreate(name, sizeof(name) - 1, nullptr, 0, &process, &space);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("processCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Created and not started, so this process never executes an instruction. Ending it still has to
  // collect the thread, which nothing else would ever reach.
  desktop::ThreadHandle thread;
  error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                      reinterpret_cast<void *>(0x20000), nullptr, &thread);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("threadCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // A handle that names the process and cannot stop it. Ending a process is separate from putting
  // a thread into one: the two are opposite kinds of power over it. kAccess is 14.
  desktop::ProcessHandle inert;
  if (desktop::base::handleDuplicate(process, desktop::ProcessRights::kCreateThread, &inert) ==
      desktop::SystemCallError::kSuccess) {
    debugf("Terminating through a handle that may not: %ld.\n",
           static_cast<long>(desktop::base::processTerminate(inert, 1)));

    desktop::base::handleClose(inert);
  }

  debugf("Terminating it with code 42: %ld.\n",
         static_cast<long>(desktop::base::processTerminate(process, 42)));

  long code = 0;
  error = waitForProcess(process, &code, -1);
  debugf("Waiting for it: %ld, exit code %ld.\n", static_cast<long>(error), code);

  // Terminating a process that has already ended is a success and does not rewrite the code it
  // ended with -- the first caller is the one that decides.
  long unchanged = 0;
  desktop::base::processTerminate(process, 7);
  waitForProcess(process, &unchanged, 0);
  debugf("Terminating it again: its code is still %ld.\n", unchanged);

  desktop::base::handleClose(thread);
  debugf("Closing its handles: %ld, %ld.\n", static_cast<long>(desktop::base::handleClose(process)),
         static_cast<long>(desktop::base::handleClose(space)));

  return 0;
}

// The one thing none of the results above can show: that a process which has ended is holding
// nothing. Every turn builds a process with threads, ends it and waits for it to be over, and the
// memory each turn spends -- four kernel stack pages per thread, an address space and the tables in
// it -- has to come back before the next one asks for it.
//
// The check is the loop after it. Half a gigabyte of pages produced and touched, on a machine with
// rather less than that free, which only succeeds if the processes really did give everything back.
static int churnProcesses() {
  constexpr size_t kPageSize = 0x1000;
  constexpr int kTurns = 256;
  constexpr int kThreads = 4;

  for (int turn = 0; turn < kTurns; ++turn) {
    const char name[] = "Churn";
    desktop::ProcessHandle process;
    desktop::AddressSpaceHandle space;

    auto error = desktop::base::processCreate(name, sizeof(name) - 1, nullptr, 0, &process, &space);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("processCreate failed on turn %d with %ld.\n", turn, static_cast<long>(error));
      return 1;
    }

    // All of them before any of them runs, for the reason exitChildProcess gives.
    desktop::ThreadHandle threads[kThreads];
    for (int i = 0; i < kThreads; ++i) {
      error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                          reinterpret_cast<void *>(0x20000), nullptr, &threads[i]);
      if (error != desktop::SystemCallError::kSuccess) {
        debugf("threadCreate failed on turn %d with %ld.\n", turn, static_cast<long>(error));
        return 1;
      }
    }

    // Half of the first process's threads are asked to run and half are never started, so that both
    // kinds are covered. The remaining turns leave every thread suspended: repeating a deliberate
    // fatal page fault hundreds of times only floods the kernel's diagnostics and adds no coverage.
    if (!turn) {
      for (int i = 0; i < kThreads; i += 2) {
        desktop::base::threadStart(threads[i]);
      }
    }

    // A turn where the scheduler had not reached any of them yet needs telling. One that has
    // already ended takes this as a success and keeps the code it ended with.
    desktop::base::processTerminate(process, turn);

    long code = 0;
    error = waitForProcess(process, &code, -1);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("Waiting for a child failed on turn %d with %ld.\n", turn, static_cast<long>(error));
      return 1;
    }

    for (int i = 0; i < kThreads; ++i) {
      desktop::base::handleClose(threads[i]);
    }

    desktop::base::handleClose(process);
    desktop::base::handleClose(space);
  }

  debugf("Built, ended and collected %d processes of %d threads each.\n", kTurns, kThreads);

  constexpr size_t kTurnPages = 512;
  constexpr int kSweepTurns = 64;
  for (int turn = 0; turn < kSweepTurns; ++turn) {
    desktop::PagesetHandle each;
    desktop::VmarHandle region;
    uintptr_t start = 0;

    auto error = desktop::base::pagesetCreate(kTurnPages * kPageSize, &each);
    if (error == desktop::SystemCallError::kSuccess) {
      error = desktop::base::pagesetAlloc(each, 0, kTurnPages * kPageSize);
    }

    if (error == desktop::SystemCallError::kSuccess) {
      error = desktop::base::vmarReserve(desktop::kCurrentAddressSpace, kTurnPages * kPageSize,
                                         &start, &region);
    }

    if (error != desktop::SystemCallError::kSuccess) {
      debugf("Preparing turn %d of the memory check failed with %ld.\n", turn,
             static_cast<long>(error));
      return 1;
    }

    desktop::VmarMapRequest request{};
    request.vmar = region;
    request.size = kTurnPages * kPageSize;
    request.protection = static_cast<long>(desktop::MemoryPermissions::kReadWrite);
    request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
    request.pageset = each;

    uintptr_t mapped = 0;
    error = desktop::base::vmarMap(&request, &mapped);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("Mapping turn %d of the memory check failed with %ld.\n", turn,
             static_cast<long>(error));
      return 1;
    }

    for (size_t page = 0; page < kTurnPages; ++page) {
      reinterpret_cast<char *>(mapped)[page * kPageSize] = static_cast<char>(turn);
    }

    desktop::base::handleClose(each);
    desktop::base::handleClose(region);
  }

  debugf("And %d megabytes of memory produced afterwards, so nothing was left behind.\n",
         kSweepTurns * 2);

  return 0;
}

// Exercises the object wrappers: the same system calls with the error code turned back into the
// exception the kernel raised, and the handle owned by something that closes it.
//
// Three claims are being checked, and only the first is about a call working. That a failure
// arrives as the exception kernel/syscall/error.cpp would have mapped it from, caught by its own
// type -- which is a statement about typeinfo crossing out of libbase-cpp.so rather than about C++,
// and the thing that quietly stops working if the Export on those classes goes. That a wrapper
// closes its handle exactly once, which the handle captured out of a scope and closed again
// afterwards is what shows. And that the outcomes which are not failures -- nothing to read yet, a
// wait that found nothing -- answer rather than raise.
static int useObjects() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 16;

  int failures = 0;

  // What the scope below leaves behind, so that closing it afterwards can say whether the
  // destructor had already done it.
  desktop::VmarHandle abandoned;

  try {
    auto vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kPages * kPageSize);
    abandoned = vmar.handle();

    debugf("Reserved %llu pages at %p, handle %llu, through the wrappers.\n",
           static_cast<unsigned long long>(vmar.size() / kPageSize),
           reinterpret_cast<void *>(vmar.start()),
           static_cast<unsigned long long>(static_cast<uint64_t>(vmar.handle())));

    // The value comes back rather than going through a pointer, which is the whole difference
    // between this and vmarAlloc.
    auto memory = reinterpret_cast<unsigned char *>(
        vmar.alloc(4 * kPageSize, desktop::MemoryPermissions::kReadWrite));
    strcpy(reinterpret_cast<char *>(memory), "Written through the wrapper.");
    debugf("Allocated %p, which says \"%s\".\n", static_cast<void *>(memory),
           reinterpret_cast<char *>(memory));

    // A pageset placed in the same reservation, with the protection and cache attributes spelled as
    // the enumerations they are rather than as the longs the call carries them as.
    auto pageset = desktop::base::Pageset::create(2 * kPageSize);
    pageset.alloc(0, pageset.size());

    auto mapped = reinterpret_cast<unsigned char *>(
        vmar.map(pageset, pageset.size(), desktop::MemoryPermissions::kReadWrite));
    strcpy(reinterpret_cast<char *>(mapped), "Written through a mapping.");
    debugf("Mapped %llu bytes of pageset at %p, which says \"%s\".\n",
           static_cast<unsigned long long>(pageset.size()), static_cast<void *>(mapped),
           reinterpret_cast<char *>(mapped));

    // A second name for the same reservation, which describes the same extent: the two handles name
    // one object, so what the wrapper carries beside the handle comes across with it.
    auto copy = vmar.duplicate(desktop::VmarRights::kAll);
    if ((copy.start() != vmar.start()) || (copy.size() != vmar.size())) {
      debugf("A duplicated reservation described %p/%llu rather than %p/%llu.\n",
             reinterpret_cast<void *>(copy.start()), static_cast<unsigned long long>(copy.size()),
             reinterpret_cast<void *>(vmar.start()), static_cast<unsigned long long>(vmar.size()));
      ++failures;
    } else {
      debugf("A duplicate of it describes the same %llu pages at the same address.\n",
             static_cast<unsigned long long>(copy.size() / kPageSize));
    }

    // Moving takes the handle with it and leaves nothing behind, so the source's destructor has
    // nothing to close and the reservation goes exactly once.
    auto duplicated = copy.handle();
    auto moved = std::move(copy);
    // Owned's move contract explicitly leaves the source empty and valid() only reads that handle.
    if (copy.valid() || // NOLINT(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
        !(moved.handle() == duplicated)) {
      debugf("Moving a wrapper left the source valid, or moved the wrong handle.\n");
      ++failures;
    }

    // Giving up ownership without closing, for a handle about to be handed to something that will
    // close it. What comes back has to still name the reservation.
    auto released = moved.release();
    if (moved.valid()) {
      debugf("Releasing a wrapper left it holding something.\n");
      ++failures;
    }

    debugf("Closing the released duplicate by hand: %ld.\n",
           static_cast<long>(desktop::base::handleClose(released)));
  } catch (const std::exception &thrown) {
    debugf("The reservation wrappers raised %s.\n", thrown.what());
    return 1;
  }

  // The scope is over, so the destructor has run. kBadFile is EBADF, which is 9: the handle names
  // nothing, which is what closing it exactly once looks like from here.
  debugf("Closing the reservation the destructor already closed: %ld.\n",
         static_cast<long>(desktop::base::handleClose(abandoned)));

  // Each of the failures below is caught by the type it should be rather than by std::exception.
  // Matching by type is the claim; a catch that fell through to the base would prove nothing about
  // which exception arrived, or about whose typeinfo it was compared against.
  auto vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kPages * kPageSize);

  try {
    desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kPageSize, vmar.start());
    debugf("Reserving an address that is already taken did not raise.\n");
    ++failures;
  } catch (const desktop::AlreadyExistsException &) {
    debugf("Reserving an address that is already taken: AlreadyExistsException.\n");
  } catch (const std::exception &thrown) {
    debugf("Reserving an address that is already taken raised %s instead.\n", thrown.what());
    ++failures;
  }

  try {
    vmar.alloc(kPageSize, desktop::MemoryPermissions::kReadWrite, vmar.start() + (1 << 20));
    debugf("Allocating outside the reservation did not raise.\n");
    ++failures;
  } catch (const desktop::OutOfBoundsException &thrown) {
    // And the way back: the code the call originally returned, which is what a catch site reports
    // when it has to answer in the error-code convention. ERANGE, which is 34.
    debugf("Allocating outside the reservation: OutOfBoundsException, which is %ld again.\n",
           static_cast<long>(desktop::base::errorOf(thrown)));
  } catch (const std::exception &thrown) {
    debugf("Allocating outside the reservation raised %s instead.\n", thrown.what());
    ++failures;
  }

  try {
    vmar.alloc(kPageSize, desktop::MemoryPermissions::kReadWrite, vmar.start() + 1);
    debugf("Allocating at an unaligned address did not raise.\n");
    ++failures;
  } catch (const desktop::InvalidParameterException &) {
    debugf("Allocating at an unaligned address: InvalidParameterException.\n");
  } catch (const std::exception &thrown) {
    debugf("Allocating at an unaligned address raised %s instead.\n", thrown.what());
    ++failures;
  }

  vmar.close();

  try {
    vmar.alloc(kPageSize, desktop::MemoryPermissions::kReadWrite);
    debugf("Allocating from a closed reservation did not raise.\n");
    ++failures;
  } catch (const desktop::BadHandleException &) {
    debugf("Allocating from the reservation after closing it: BadHandleException.\n");
  } catch (const std::exception &thrown) {
    debugf("Allocating from a closed reservation raised %s instead.\n", thrown.what());
    ++failures;
  }

  // check() on its own, over a call this layer has no wrapper for. A reserved handle holds no
  // reference, so there is nothing for closing it to release.
  try {
    desktop::base::check(desktop::base::handleClose(desktop::kCurrentProcess));
    debugf("Closing a reserved handle did not raise.\n");
    ++failures;
  } catch (const desktop::InvalidParameterException &) {
    debugf("Closing a reserved handle through check(): InvalidParameterException.\n");
  } catch (const std::exception &thrown) {
    debugf("Closing a reserved handle raised %s instead.\n", thrown.what());
    ++failures;
  }

  // Still running, so there is no exit code to read. It is an answer rather than a failure, and
  // tryExitCode is the form that says so.
  desktop::base::ProcessRef self(desktop::kCurrentProcess);
  long code = 0;
  if (self.tryExitCode(&code)) {
    debugf("This process reported an exit code of %ld while it was still running.\n", code);
    ++failures;
  } else {
    debugf("Asking this process for its exit code while it runs: not yet, and no exception.\n");
  }

  // The same shape on a channel and on a port: nothing there is false rather than a throw, which is
  // what lets a caller drain either in a loop.
  auto channels = desktop::base::ChannelRef::create();
  unsigned char buffer[64];
  desktop::HandleInfo carried[4];
  size_t size = sizeof(buffer);
  size_t count = sizeof(carried) / sizeof(carried[0]);

  if (channels.first.tryRead(buffer, &size, carried, &count)) {
    debugf("Reading an empty channel produced a message.\n");
    ++failures;
  } else {
    debugf("Reading an empty channel: nothing yet, and no exception.\n");
  }

  const char greeting[] = "Sent through the channel wrapper.";
  channels.second.write(greeting, sizeof(greeting));

  size = sizeof(buffer);
  count = sizeof(carried) / sizeof(carried[0]);
  if (channels.first.tryRead(buffer, &size, carried, &count)) {
    debugf("And after a write: \"%s\", %llu bytes, %llu handles.\n",
           reinterpret_cast<char *>(buffer), static_cast<unsigned long long>(size),
           static_cast<unsigned long long>(count));
  } else {
    debugf("Reading a channel that was just written to found nothing.\n");
    ++failures;
  }

  auto port = desktop::base::Port::create();
  desktop::PortPacket packets[2] = {};
  size_t taken = sizeof(packets) / sizeof(packets[0]);

  if (port.tryWait(packets, &taken)) {
    debugf("Waiting on an empty port produced a packet.\n");
    ++failures;
  } else {
    debugf("Waiting on an empty port with no timeout: nothing there, and no exception.\n");
  }

  desktop::PortPacket sent = {};
  sent.key = 0x0b1ec7;
  port.send(sent);

  auto received = port.wait();
  debugf("Sending one and waiting for it: key %llu.\n",
         static_cast<unsigned long long>(received.key));

  // Arming and disarming, where disarming a timer that was never armed is an answer rather than a
  // failure.
  auto timer = desktop::base::Timer::create();
  timer.set(desktop::kSystemCallTimerRelative, 60ull * 1000 * 1000);

  bool disarmed = timer.cancel();
  bool again = timer.cancel();
  debugf("Cancelling an armed timer: %s. Cancelling it again: %s.\n", disarmed ? "yes" : "no",
         again ? "yes" : "no");

  if (!disarmed || again) {
    ++failures;
  }

  debugf("This thread is %llu, read through the wrapper.\n",
         static_cast<unsigned long long>(desktop::base::ThreadRef(desktop::kCurrentThread).id()));

  if (failures) {
    debugf("The object wrappers failed %d check(s).\n", failures);
  } else {
    debugf("The object wrappers behaved.\n");
  }

  return failures;
}

// The shell somebody is left sitting in front of once the tests are done.
//
// No stream is chosen for it and nothing is captured: a process given none opens the console
// itself, which is the keyboard and the screen. That is the difference between this and useZsh,
// which hands zsh a channel of its own so a script's output can be read back.
static desktop::base::Task shellLauncher(desktop::base::Executor &executor,
                                         desktop::rpc::Loader::Client &loader) {
  auto request = loader.launchRequest();
  request.setName("zsh");

  auto arguments = request.initArguments(1);
  arguments.set(0, "zsh");

  auto environment = request.initEnvironment(5);
  environment.set(0, "PATH=/Desktop/Apps");

  // The one shell here whose home is a place it can write. /Home is the namespace's link to a
  // directory on the configured home volume, so this is where .zshrc is read from and where the
  // history is kept -- and it is why this shell's settings survive a reboot and the scripted ones
  // above, which keep HOME=/, still do not have any.
  environment.set(1, "HOME=/Home");

  // The terminal ports/zsh/termcap.c describes, which is the one the console is. This is what puts
  // the shell on its own line editor: the scripted runs above stay on TERM=dumb, where zsh cannot
  // find a terminal and reads a line the plain way, so their output stays byte for byte what it
  // was.
  environment.set(2, "TERM=xterm-256color");
  environment.set(3, "PWD=/Home");
  environment.set(4, "COLORTERM=truecolor");

  auto launched = co_await request.send();
  if (!launched.ok()) {
    printf("The shell could not be started (%ld).\n", static_cast<long>(launched.status()));
    executor.stop();
    co_return;
  }

  desktop::base::Process child{desktop::base::ProcessRef(launched.handles.process)};
  if (co_await desktop::base::Awaitable(executor, child.handle()) !=
      desktop::SystemCallError::kSuccess) {
    printf("Waiting for the shell failed.\n");
  } else {
    long code = -1;
    desktop::base::processGetExitCode(child.handle(), &code);
    printf("The shell exited with %ld.\n", code);
  }

  executor.stop();
}

// What the boot command line asked this run to end with: "off", "restart" or "none".
//
// Read here rather than through a library because nothing else wants it: tools/run.py writes it on
// every run, and what it decides is whether the machine stops itself or starts a shell.
static std::string endingRequested() {
  size_t length = 0;
  if (desktop::base::systemCommandLine(nullptr, 0, &length) != desktop::SystemCallError::kSuccess) {
    return "none";
  }

  std::string line(length + 1, '\0');
  size_t reported = 0;
  if (desktop::base::systemCommandLine(line.data(), line.size(), &reported) !=
      desktop::SystemCallError::kSuccess) {
    return "none";
  }

  line.resize(reported);

  // The last one wins, which is the rule the whole line is read under.
  std::string answer = "none";
  size_t at = 0;
  while ((at = line.find("power=", at)) != std::string::npos) {
    at += 6;
    auto end = line.find(' ', at);
    answer = line.substr(at, (end == std::string::npos) ? std::string::npos : (end - at));
  }

  return answer;
}

// Stops the machine through the power service, which is the last thing a headless run does.
//
// **This is the only end-to-end check of the stop there is**, and it cannot be an ordinary test
// case: what it asserts is that this process and everything beside it stop existing, which nothing
// inside them can report. tools/run.py watches for the QMP event instead, and the marker above is
// what tells it to. See services/power.md.
static desktop::base::Task stopCaller(desktop::base::Executor &executor,
                                      desktop::rpc::Power::Client &power, bool restarting) {
  if (restarting) {
    auto request = power.restartRequest();
    request.setReason("the test suite is finished");
    auto answered = co_await request.send();
    desktop::base::logError("The machine will not restart (%ld).",
                            static_cast<long>(answered.status()));
  } else {
    auto request = power.shutdownRequest();
    request.setReason("the test suite is finished");
    auto answered = co_await request.send();
    desktop::base::logError("The machine will not stop (%ld).",
                            static_cast<long>(answered.status()));
  }

  executor.stop();
}

static void stopMachine(bool restarting) {
  desktop::ChannelHandle channel;
  if (openService("power", channel) != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("The power service could not be reached, so nothing can stop.");
    return;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::handleClose(channel);
    return;
  }

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Power::kInterfaceId);
  desktop::rpc::Power::Client power(transport);
  transport.start();
  executor.spawn(stopCaller(executor, power, restarting));
  executor.run();
  desktop::base::handleClose(channel);
}

static void startShell() {
  printf("Starting a shell.\n");

  desktop::ChannelHandle channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    printf("The Loader could not be reached, so there is no shell to start.\n");
    return;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::handleClose(channel);
    return;
  }

  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(shellLauncher(executor, loader));
  executor.run();
  desktop::base::handleClose(channel);
}

// A program that asks for memory and never gives any back, inside a bound it puts on itself.
//
// Reaching the end of this is the failure: it runs until the system ends it, and a return means
// something let it out of the loop.
//
// The bound is what makes this a test rather than a stress. Without one the child takes every page
// the machine has, and while it does, every other process -- DesktopFs, Volumes, the Compositor --
// is being refused allocations across paths that are not all hardened for them, so a run that
// failed was as likely to be a service dying as anything about the kill path. With one, the pages
// it is ended over are its own, the machine keeps its memory throughout, and the fault that ends it
// arrives after a known number of them.
//
// It bounds itself rather than being bounded by the test, because a limit set from outside races
// this loop: the child would be free to take whatever it could until the call landed.
static int exhaustMemoryChild() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kChunkPages = 512;
  constexpr int kAnonymous = MAP_PRIVATE | MAP_ANONYMOUS;

  // Enough to be well past what the image and stacks cost, so the pages it is ended over are the
  // ones it asked for; small enough to be reached in a fraction of a second and to be nothing
  // beside what the machine has.
  constexpr uint64_t kLimitPages = 8192;

  uint64_t previous = 0;
  if (auto bounded =
          desktop::base::processSetPageLimit(desktop::kCurrentProcess, kLimitPages, &previous);
      bounded != desktop::SystemCallError::kSuccess) {
    return 4;
  }

  // Every process starts unbounded, so anything else here means the limit is not this one's.
  if (previous) {
    return 5;
  }

  for (;;) {
    auto chunk = mmap(nullptr, kChunkPages * kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0);
    if (chunk == MAP_FAILED) {
      // Address space is not what runs out here, and a refusal means the mapping call itself failed
      // for some other reason. The limit is not answered this way: it ends the process at a fault.
      return 3;
    }

    // Touched, because a page nothing touches costs nothing and this is trying to cost something.
    auto bytes = static_cast<volatile char *>(chunk);
    for (size_t page = 0; page < kChunkPages; ++page) {
      bytes[page * kPageSize] = 1;
    }
  }
}

// What happens when a process asks for more than it may have.
//
// The child bounds itself and runs past the bound, so the fault path ends it -- the same teardown
// an out-of-memory kill runs, under the same reserve, reached from the same place. What this
// asserts is that it went, that nothing else did, and that the machine still works afterwards.
//
// What it no longer covers is Process::largest() choosing between processes, which needed the
// machine itself to be empty to reach. That is a kernel function and is tested as one; see
// kernel/process/largest_test.cpp.
static desktop::base::Task killerClient(desktop::base::Executor &executor,
                                        desktop::rpc::Loader::Client &loader, int &failures) {
  auto request = loader.launchRequest();
  request.setName("TestSuite");
  auto arguments = request.initArguments(2);
  arguments.set(0, "TestSuite");
  arguments.set(1, "--exhaust-memory");

  auto response = co_await request.send();
  if (!response.ok()) {
    desktop::base::logError("Launching the bounded child failed with %ld.",
                            static_cast<long>(response.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto started = response.handles.process;
  if (auto status = co_await desktop::base::Awaitable(executor, started);
      status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Waiting for the bounded child failed with %ld.",
                            static_cast<long>(status));
    ++failures;
    desktop::base::handleClose(started);
    executor.stop();
    co_return;
  }

  // Ended, and ended by the limit. The small codes above are the child's own way of saying the
  // limit would not be set or was already set, and a zero would mean it returned from a loop that
  // has no way out; -1 is what the kernel ends a process over its limit with.
  long code = 0;
  desktop::base::processGetExitCode(started, &code);
  if (code != -1) {
    desktop::base::logError("The bounded child ended with %ld rather than being ended at -1.",
                            code);
    ++failures;
  }

  desktop::base::handleClose(started);

  // And the machine is still here. Memory the child was holding came back with it, so this asks for
  // some and expects to get it.
  desktop::SystemMemoryInfo after = {};
  if (desktop::base::systemMemoryInfo(&after) != desktop::SystemCallError::kSuccess) {
    ++failures;
  }

  constexpr size_t kProof = 64 * 0x1000;
  auto proof = mmap(nullptr, kProof, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (proof == MAP_FAILED) {
    desktop::base::logError("Nothing could be allocated after the bounded child was ended.");
    ++failures;
  } else {
    static_cast<volatile char *>(proof)[0] = 1;
    munmap(proof, kProof);
  }

  // Nothing else was ended to feed it. Every service this suite has spoken to is still there to be
  // spoken to, which the tests after this one would find out the hard way.
  desktop::base::logInfo("The bounded child was ended with %ld; %llu page(s) free afterwards.",
                         code, static_cast<unsigned long long>(after.freePages));
  executor.stop();
}

static int endsAProcessOverItsLimit() {
  desktop::ChannelHandle channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("Opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, channel, desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);

  transport.start();
  executor.spawn(killerClient(executor, loader, failures));
  executor.run();
  desktop::base::handleClose(channel);
  return failures;
}

static int runTest(const char *name, int (*test)()) {
  auto result = test();
  if (result) {
    desktop::base::logError("%s failed with %d failed check(s).", name, result);
    printf("Tests failed in %s (%d failed check%s).\n", name, result, result == 1 ? "" : "s");
  } else {
    desktop::base::logDebug("%s passed.", name);
  }

  return result;
}

static int usbStaleMappingChild() {
  constexpr const char *kPath = "/Volumes/USBTEST/UsbFixture.txt";
  auto descriptor = open(kPath, O_RDONLY);
  if (descriptor < 0) {
    return 2;
  }
  struct stat information = {};
  if (fstat(descriptor, &information) || !information.st_size) {
    return 3;
  }
  auto mapping = static_cast<const volatile unsigned char *>(
      mmap(nullptr, information.st_size, PROT_READ, MAP_SHARED, descriptor, 0));
  if (mapping == MAP_FAILED || mapping[0] != 'D') {
    return 4;
  }

  desktop::base::logInfo("USB-HOTPLUG remove-root");
  timespec pause{0, 50 * 1000 * 1000};
  bool disappeared = false;
  for (unsigned attempt = 0; attempt < 600; ++attempt) {
    struct stat mounted = {};
    if (stat("/Volumes/USBTEST", &mounted) && (errno == ENOENT || errno == ECANCELED)) {
      disappeared = true;
      break;
    }
    nanosleep(&pause, nullptr);
  }
  if (!disappeared) {
    return 5;
  }

  auto stale = mapping[0];
  desktop::base::logError("A removed USB mapping remained readable as %u.", stale);
  return 6;
}

static bool contains(const std::vector<std::string> &names, const std::string &wanted) {
  return std::find(names.begin(), names.end(), wanted) != names.end();
}

static std::vector<std::string> difference(const std::vector<std::string> &before,
                                           const std::vector<std::string> &after) {
  std::vector<std::string> result;
  for (const auto &name : before) {
    if (!contains(after, name)) {
      result.push_back(name);
    }
  }
  return result;
}

template <typename Reader> static std::vector<std::string> copyNames(Reader names) {
  std::vector<std::string> result;
  result.reserve(names.size());
  for (auto name : names) {
    result.emplace_back(name.cStr());
  }
  return result;
}

static bool checkUsbFiles(const std::string &root, bool writeFile) {
  constexpr char kContents[] = "USB storage write and flush\n";
  auto fixturePath = root + "/UsbFixture.txt";
  auto writtenPath = root + "/Written.txt";

  char fixture[16] = {};
  auto input = open(fixturePath.c_str(), O_RDONLY);
  if (input < 0 || read(input, fixture, sizeof(fixture)) != sizeof(fixture) ||
      memcmp(fixture, "DTOPDISK", 8)) {
    if (input >= 0) {
      close(input);
    }
    return false;
  }
  close(input);

  if (writeFile) {
    auto output = open(writtenPath.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0666);
    if (output < 0 || write(output, kContents, sizeof(kContents) - 1) != sizeof(kContents) - 1 ||
        fsync(output)) {
      if (output >= 0) {
        close(output);
      }
      return false;
    }
    close(output);
  }

  char written[sizeof(kContents)] = {};
  auto saved = open(writtenPath.c_str(), O_RDONLY);
  auto valid = saved >= 0 && read(saved, written, sizeof(kContents) - 1) == sizeof(kContents) - 1 &&
               !memcmp(written, kContents, sizeof(kContents) - 1);
  if (saved >= 0) {
    close(saved);
  }
  return valid;
}

struct HeldBlock {
  std::string name;
  desktop::base::Channel channel;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::Block::Client> block;
};

static desktop::base::Async<std::vector<HeldBlock>>
holdBlocks(desktop::base::Executor &executor, desktop::rpc::DeviceRegistry::Client &devices,
           const std::vector<std::string> &names) {
  std::vector<HeldBlock> held;
  held.reserve(names.size());
  for (const auto &name : names) {
    auto request = devices.openRequest();
    request.setName(name.c_str());
    auto response = co_await request.send();
    if (!response.ok()) {
      continue;
    }
    HeldBlock item;
    item.name = name;
    item.channel = desktop::base::Channel(desktop::base::ChannelRef(response.handles.device));
    item.transport = std::make_unique<desktop::base::rpc::Client>(
        executor, item.channel.handle(), desktop::rpc::Block::kInterfaceId);
    item.block = std::make_unique<desktop::rpc::Block::Client>(*item.transport);
    item.transport->start();
    held.push_back(std::move(item));
  }
  co_return held;
}

static desktop::base::Async<std::vector<HeldBlock>>
holdVolumes(desktop::base::Executor &executor, desktop::rpc::VolumeRegistry::Client &volumes,
            const std::vector<std::string> &names) {
  std::vector<HeldBlock> held;
  held.reserve(names.size());
  for (const auto &name : names) {
    auto request = volumes.openRequest();
    request.setName(name.c_str());
    auto response = co_await request.send();
    if (!response.ok()) {
      continue;
    }
    HeldBlock item;
    item.name = name;
    item.channel = desktop::base::Channel(desktop::base::ChannelRef(response.handles.volume));
    item.transport = std::make_unique<desktop::base::rpc::Client>(
        executor, item.channel.handle(), desktop::rpc::Block::kInterfaceId);
    item.block = std::make_unique<desktop::rpc::Block::Client>(*item.transport);
    item.transport->start();
    held.push_back(std::move(item));
  }
  co_return held;
}

static desktop::base::Async<bool> heldBlockCanceled(HeldBlock &held) {
  auto response = co_await held.block->infoRequest().send();
  co_return !response.ok() && response.status() == desktop::SystemCallError::kCanceled;
}

static std::string usbMount(uint64_t *inode = nullptr) {
  auto directory = opendir("/Volumes");
  if (!directory) {
    return {};
  }
  std::string result;
  while (auto entry = readdir(directory)) {
    std::string_view name(entry->d_name);
    if (name == "USBTEST" || name.starts_with("USBTEST (")) {
      result = "/Volumes/" + std::string(name);
      if (inode) {
        *inode = entry->d_ino;
      }
      break;
    }
  }
  closedir(directory);
  return result;
}

static bool waitForUsbMount(std::string &path, struct stat &identity, uint64_t &mountInode) {
  timespec pause{0, 50 * 1000 * 1000};
  for (unsigned attempt = 0; attempt < 600; ++attempt) {
    path = usbMount(&mountInode);
    if (!path.empty() && !stat(path.c_str(), &identity)) {
      return true;
    }
    nanosleep(&pause, nullptr);
  }
  return false;
}

static bool waitForUsbRemoval() {
  timespec pause{0, 50 * 1000 * 1000};
  for (unsigned attempt = 0; attempt < 600; ++attempt) {
    if (usbMount().empty()) {
      return true;
    }
    nanosleep(&pause, nullptr);
  }
  return false;
}

static desktop::base::Task usbHotplugCaller(desktop::base::Executor &executor,
                                            desktop::rpc::DeviceRegistry::Client &devices,
                                            desktop::rpc::VolumeRegistry::Client &volumes,
                                            desktop::rpc::Vfs::Client &vfs,
                                            desktop::rpc::Loader::Client &loader, int &failures) {
  auto deviceSnapshotRequest = devices.watchRequest();
  deviceSnapshotRequest.setClass("block");
  auto deviceSnapshot = co_await deviceSnapshotRequest.send();
  auto volumeSnapshot = co_await volumes.watchRequest().send();
  if (!deviceSnapshot.ok() || !volumeSnapshot.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }
  auto deviceGeneration = deviceSnapshot.results().getGeneration();
  auto volumeGeneration = volumeSnapshot.results().getGeneration();
  auto deviceNames = copyNames(deviceSnapshot.results().getDevices());
  auto volumeNames = copyNames(volumeSnapshot.results().getVolumes());
  auto heldDevices = co_await holdBlocks(executor, devices, deviceNames);
  auto heldVolumes = co_await holdVolumes(executor, volumes, volumeNames);

  auto rootAnswer = co_await vfs.rootRequest().send();
  if (!rootAnswer.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }
  desktop::base::Channel rootChannel(desktop::base::ChannelRef(rootAnswer.handles.root));
  desktop::base::rpc::Client rootTransport(executor, rootChannel.handle(),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  rootTransport.start();
  auto openedFile = co_await desktop::vfs::openPath(
      executor, root, "/Volumes/USBTEST/UsbFixture.txt", rootAnswer.results().getDevice());
  if (!openedFile.ok() || !openedFile.file.isValid()) {
    ++failures;
    executor.stop();
    co_return;
  }
  desktop::base::Channel fileChannel(desktop::base::ChannelRef(openedFile.file));
  desktop::base::rpc::Client fileTransport(executor, fileChannel.handle(),
                                           desktop::rpc::File::kInterfaceId);
  desktop::rpc::File::Client oldFile(fileTransport);
  fileTransport.start();

  struct stat firstIdentity = {};
  std::string firstMount;
  uint64_t firstMountInode = 0;
  if (!waitForUsbMount(firstMount, firstIdentity, firstMountInode) ||
      !checkUsbFiles(firstMount, true)) {
    ++failures;
    executor.stop();
    co_return;
  }

  auto childRequest = loader.launchRequest();
  childRequest.setName("TestSuite");
  auto arguments = childRequest.initArguments(2);
  arguments.set(0, "TestSuite");
  arguments.set(1, "--usb-stale-map");
  auto childAnswer = co_await childRequest.send();
  if (!childAnswer.ok() ||
      co_await desktop::base::Awaitable(executor, childAnswer.handles.process) !=
          desktop::SystemCallError::kSuccess) {
    ++failures;
    executor.stop();
    co_return;
  }
  long childCode = 0;
  desktop::base::processGetExitCode(childAnswer.handles.process, &childCode);
  desktop::base::handleClose(childAnswer.handles.process);
  if (childCode != -1) {
    desktop::base::logError("The stale USB mapping child exited with %ld.", childCode);
    ++failures;
  }

  auto deviceRemovedRequest = devices.watchRequest();
  deviceRemovedRequest.setClass("block");
  deviceRemovedRequest.setGeneration(deviceGeneration);
  auto deviceRemoved = co_await deviceRemovedRequest.send();
  auto volumeRemovedRequest = volumes.watchRequest();
  volumeRemovedRequest.setGeneration(volumeGeneration);
  auto volumeRemoved = co_await volumeRemovedRequest.send();
  if (!deviceRemoved.ok() || !volumeRemoved.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }
  auto afterDeviceRemoval = copyNames(deviceRemoved.results().getDevices());
  auto afterVolumeRemoval = copyNames(volumeRemoved.results().getVolumes());
  auto removedDevices = difference(deviceNames, afterDeviceRemoval);
  auto removedVolumes = difference(volumeNames, afterVolumeRemoval);
  if ((removedDevices.size() != 1) || (removedVolumes.size() != 1)) {
    ++failures;
  } else {
    for (auto &held : heldDevices) {
      if ((held.name == removedDevices[0]) && !(co_await heldBlockCanceled(held))) {
        ++failures;
      }
    }
    for (auto &held : heldVolumes) {
      if ((held.name == removedVolumes[0]) && !(co_await heldBlockCanceled(held))) {
        ++failures;
      }
    }
  }
  auto oldFileAnswer = co_await oldFile.infoRequest().send();
  if (oldFileAnswer.ok() || oldFileAnswer.status() != desktop::SystemCallError::kCanceled) {
    ++failures;
  }

  desktop::base::logInfo("USB-HOTPLUG add-nested");
  auto deviceAddedRequest = devices.watchRequest();
  deviceAddedRequest.setClass("block");
  deviceAddedRequest.setGeneration(deviceRemoved.results().getGeneration());
  auto deviceAdded = co_await deviceAddedRequest.send();
  auto volumeAddedRequest = volumes.watchRequest();
  volumeAddedRequest.setGeneration(volumeRemoved.results().getGeneration());
  auto volumeAdded = co_await volumeAddedRequest.send();
  struct stat secondIdentity = {};
  std::string secondMount;
  uint64_t secondMountInode = 0;
  if (!deviceAdded.ok() || !volumeAdded.ok() ||
      !waitForUsbMount(secondMount, secondIdentity, secondMountInode) ||
      !checkUsbFiles(secondMount, false)) {
    ++failures;
    executor.stop();
    co_return;
  }
  auto afterDeviceAddition = copyNames(deviceAdded.results().getDevices());
  auto afterVolumeAddition = copyNames(volumeAdded.results().getVolumes());
  auto addedDevices = difference(afterDeviceAddition, afterDeviceRemoval);
  auto addedVolumes = difference(afterVolumeAddition, afterVolumeRemoval);
  // The mount point is the same path as before and the volume behind it is not: a name is only
  // spoken for while something is mounted under it, so a stick that has been out and comes back is
  // at /Volumes/USBTEST again -- while its device, its mount point inode and its registry names are
  // all new, because it is a different volume that happens to be labelled the same.
  if ((addedDevices.size() != 1) || (addedVolumes.size() != 1) || removedDevices.empty() ||
      removedVolumes.empty() || (addedDevices[0] == removedDevices[0]) ||
      (addedVolumes[0] == removedVolumes[0]) || (secondIdentity.st_dev == firstIdentity.st_dev) ||
      (secondMountInode == firstMountInode) || (secondMount != firstMount)) {
    ++failures;
  }

  desktop::base::logInfo("USB-HOTPLUG remove-nested");
  auto secondDeviceRemovedRequest = devices.watchRequest();
  secondDeviceRemovedRequest.setClass("block");
  secondDeviceRemovedRequest.setGeneration(deviceAdded.results().getGeneration());
  auto secondDeviceRemoved = co_await secondDeviceRemovedRequest.send();
  auto secondVolumeRemovedRequest = volumes.watchRequest();
  secondVolumeRemovedRequest.setGeneration(volumeAdded.results().getGeneration());
  auto secondVolumeRemoved = co_await secondVolumeRemovedRequest.send();
  if (!secondDeviceRemoved.ok() || !secondVolumeRemoved.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }
  if (!waitForUsbRemoval()) {
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::logInfo("USB-HOTPLUG reinsert-nested");
  auto reinsertedDeviceRequest = devices.watchRequest();
  reinsertedDeviceRequest.setClass("block");
  reinsertedDeviceRequest.setGeneration(secondDeviceRemoved.results().getGeneration());
  auto reinsertedDevice = co_await reinsertedDeviceRequest.send();
  auto reinsertedVolumeRequest = volumes.watchRequest();
  reinsertedVolumeRequest.setGeneration(secondVolumeRemoved.results().getGeneration());
  auto reinsertedVolume = co_await reinsertedVolumeRequest.send();
  struct stat thirdIdentity = {};
  std::string thirdMount;
  uint64_t thirdMountInode = 0;
  if (!reinsertedDevice.ok() || !reinsertedVolume.ok() ||
      !waitForUsbMount(thirdMount, thirdIdentity, thirdMountInode) ||
      !checkUsbFiles(thirdMount, false)) {
    ++failures;
  } else {
    auto finalDevices = copyNames(reinsertedDevice.results().getDevices());
    auto finalVolumes = copyNames(reinsertedVolume.results().getVolumes());
    auto readdedDevices =
        difference(finalDevices, copyNames(secondDeviceRemoved.results().getDevices()));
    auto readdedVolumes =
        difference(finalVolumes, copyNames(secondVolumeRemoved.results().getVolumes()));
    if ((readdedDevices.size() != 1) || (readdedVolumes.size() != 1) || addedDevices.empty() ||
        addedVolumes.empty() || (readdedDevices[0] == addedDevices[0]) ||
        (readdedVolumes[0] == addedVolumes[0]) || (thirdIdentity.st_dev == secondIdentity.st_dev) ||
        (thirdMountInode == secondMountInode) || (thirdMount != secondMount)) {
      ++failures;
    }
  }

  for (auto &held : heldDevices) {
    held.transport->stop();
  }
  for (auto &held : heldVolumes) {
    held.transport->stop();
  }
  fileTransport.stop();
  rootTransport.stop();
  desktop::base::logInfo("USB-HOTPLUG complete");
  executor.stop();
  co_return;
}

// Asks the firmware about the machine's power, through the same interface evaluateAcpiObject uses.
//
// Whether there is a battery is the machine's business: neither QEMU machine has one and a laptop
// does, so either answer passes. What is asserted is what the service promises about any reading
// it sends -- see Battery in services/power/power.capnp -- and each reading is logged, because
// whether the figures match the machine is something only a person can check.
static int readAcpiBatteries() {
#ifndef __x86_64__
  return 0;
#else
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  desktop::ChannelHandle devices;
  if (auto status = openService("devices", devices); status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI-POWER: opening \"devices\" failed with %ld.",
                            static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  desktop::ChannelHandle device;
  {
    desktop::base::rpc::Client transport(executor, devices,
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(openDevice(executor, registry, "firmware/0", device, failures));
    executor.run();
    transport.stop();
  }

  desktop::base::handleClose(devices);

  if (!device.isValid()) {
    return 0;
  }

  desktop::base::rpc::Client transport(executor, device, desktop::rpc::Acpi::kInterfaceId);
  desktop::rpc::Acpi::Client firmware(transport);
  transport.start();
  executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Acpi::Client &firmware,
                    int &failures) -> desktop::base::Task {
    auto batteries = co_await firmware.batteriesRequest().send();
    if (!batteries.ok()) {
      desktop::base::logError("ACPI-POWER: asking for the batteries failed with %ld.",
                              static_cast<long>(batteries.status()));
      ++failures;
    } else {
      auto listed = batteries.results().getBatteries();
      desktop::base::logInfo("ACPI-POWER: the namespace describes %llu battery(s).",
                             static_cast<unsigned long long>(listed.size()));

      std::vector<std::string> paths;
      for (auto battery : listed) {
        std::string path = battery.getPath().cStr();
        desktop::base::logInfo(
            "ACPI-POWER: %s installed=%d discharging=%d charging=%d critical=%d remaining=%u "
            "lastFull=%u design=%u %s percent=%u rate=%u seconds=%u model=\"%s\" serial=\"%s\"",
            path.c_str(), battery.getInstalled(), battery.getDischarging(), battery.getCharging(),
            battery.getCritical(), battery.getRemaining(), battery.getLastFull(),
            battery.getDesignCapacity(), battery.getMilliwattHours() ? "mWh" : "mAh",
            battery.getPercent(), battery.getRate(), battery.getSeconds(),
            battery.getModel().cStr(), battery.getSerial().cStr());

        // The path is what tells two batteries apart.
        if (path.empty() || (std::find(paths.begin(), paths.end(), path) != paths.end())) {
          desktop::base::logError("ACPI-POWER: a battery has an empty or repeated path.");
          ++failures;
        }
        paths.push_back(path);

        auto percent = battery.getPercent();
        if ((percent > 100) && (percent != 255)) {
          desktop::base::logError("ACPI-POWER: %s reports %u percent.", path.c_str(), percent);
          ++failures;
        }

        // A percentage is only worked out against a last full charge the firmware gave.
        if ((percent != 255) && (battery.getLastFull() == 0)) {
          desktop::base::logError("ACPI-POWER: %s has a percentage and no last full charge.",
                                  path.c_str());
          ++failures;
        }

        // A time is only worked out from a rate the firmware gave.
        if ((battery.getRate() == 0) && (battery.getSeconds() != 0)) {
          desktop::base::logError("ACPI-POWER: %s has a time remaining and no rate.", path.c_str());
          ++failures;
        }

        // An empty bay is not read, so every figure has to be the default.
        if (!battery.getInstalled() &&
            ((percent != 255) || battery.getRemaining() || battery.getLastFull() ||
             battery.getDesignCapacity() || battery.getRate() || battery.getSeconds() ||
             battery.getDischarging() || battery.getCharging() || battery.getCritical())) {
          desktop::base::logError("ACPI-POWER: %s is not installed and reports a reading.",
                                  path.c_str());
          ++failures;
        }
      }
    }

    auto adapter = co_await firmware.acAdapterRequest().send();
    if (!adapter.ok()) {
      desktop::base::logError("ACPI-POWER: asking for the AC adapter failed with %ld.",
                              static_cast<long>(adapter.status()));
      ++failures;
    } else {
      bool present = adapter.results().getPresent();
      bool online = adapter.results().getOnline();
      desktop::base::logInfo("ACPI-POWER: AC adapter present=%d online=%d", present, online);

      // `online` means nothing without an adapter, and the service leaves it false.
      if (!present && online) {
        desktop::base::logError("ACPI-POWER: no AC adapter and one reported online.");
        ++failures;
      }
    }

    executor.stop();
  }(executor, firmware, failures));

  executor.run();
  transport.stop();

  return failures ? 1 : 0;
#endif
}

// Asks the firmware to evaluate a namespace object, through the interface the ACPI service answers
// on firmware/0.
//
// What it proves is the path an ordinary caller takes and the hop the service makes underneath it:
// the call arrives on the service's executor, is handed to the thread that owns the interpreter,
// and the reply is written back on the executor once that thread is done. A service that ran the
// interpreter on its executor would answer this too, and would stop answering anything else while a
// control method slept.
static int evaluateAcpiObject() {
#ifndef __x86_64__
  return 0;
#else
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  desktop::ChannelHandle devices;
  if (auto status = openService("devices", devices); status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI: opening \"devices\" failed with %ld.",
                            static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  desktop::ChannelHandle device;
  {
    desktop::base::rpc::Client transport(executor, devices,
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(openDevice(executor, registry, "firmware/0", device, failures));
    executor.run();
    transport.stop();
  }

  desktop::base::handleClose(devices);

  if (!device.isValid()) {
    // A machine with no ACPI has no firmware/0 and nothing to ask.
    return 0;
  }

  desktop::base::rpc::Client transport(executor, device, desktop::rpc::Acpi::kInterfaceId);
  desktop::rpc::Acpi::Client firmware(transport);
  transport.start();
  executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Acpi::Client &firmware,
                    int &failures) -> desktop::base::Task {
    // Three shapes out of one namespace, which is the whole of what evaluate has to carry: an
    // integer, a buffer, and a package with packages in it. All three are on any machine that has
    // an ACPI namespace at all, so what is checked is the encoding rather than what a particular
    // firmware chose to put behind a name.
    struct Expectation {
      const char *path;
      ::Value::Which shape;
      const char *what;
    };

    const Expectation kExpected[] = {
        {"\\_SB.PCI0._UID", ::Value::Which::INTEGER, "an integer"},
        {"\\_SB.PCI0._CRS", ::Value::Which::BUFFER, "a buffer"},
        {"\\_SB.PCI0._PRT", ::Value::Which::PACKAGE, "a package"},
    };

    for (const auto &expected : kExpected) {
      auto request = firmware.evaluateRequest();
      request.setPath(expected.path);

      auto answered = co_await request.send();
      if (!answered.ok()) {
        desktop::base::logError("ACPI: evaluating %s failed with %ld.", expected.path,
                                static_cast<long>(answered.status()));
        ++failures;
        continue;
      }

      auto result = answered.results().getResult();
      if (result.which() != expected.shape) {
        desktop::base::logError("ACPI: %s is not %s.", expected.path, expected.what);
        ++failures;
        continue;
      }

      switch (result.which()) {
      case ::Value::Which::INTEGER:
        desktop::base::logInfo("ACPI: the PCI host bridge is _UID %llu.",
                               static_cast<unsigned long long>(result.getInteger()));
        break;

      case ::Value::Which::BUFFER:
        if (result.getBuffer().size() == 0) {
          desktop::base::logError("ACPI: %s is an empty buffer.", expected.path);
          ++failures;
        } else {
          desktop::base::logInfo("ACPI: the PCI host bridge describes itself in %llu byte(s).",
                                 static_cast<unsigned long long>(result.getBuffer().size()));
        }

        break;

      case ::Value::Which::PACKAGE: {
        // Every entry of a routing table is itself a package of four, which is what says the
        // nesting survived the encoding rather than being flattened.
        auto entries = result.getPackage();
        auto nested = entries.size() && (entries[0].which() == ::Value::Which::PACKAGE);
        if (!nested) {
          desktop::base::logError("ACPI: %s did not come back with packages inside it.",
                                  expected.path);
          ++failures;
        } else {
          desktop::base::logInfo("ACPI: the routing table has %llu entry(s) of %llu element(s).",
                                 static_cast<unsigned long long>(entries.size()),
                                 static_cast<unsigned long long>(entries[0].getPackage().size()));
        }

        break;
      }

      default:
        break;
      }
    }

    // An object that is not there has to be refused rather than answered with something somebody
    // could mistake for a reading.
    auto missing = firmware.evaluateRequest();
    missing.setPath("\\_SB.NOPE._STA");
    if ((co_await missing.send()).ok()) {
      desktop::base::logError("ACPI: evaluating an object that does not exist answered anyway.");
      ++failures;
    }

    executor.stop();
  }(executor, firmware, failures));

  executor.run();
  transport.stop();

  return failures ? 1 : 0;
#endif
}

// Asks the emulator to press the power button, and waits for the ACPI service to say it happened.
//
// This is the whole event path, end to end and asserted rather than logged: QEMU raises the fixed
// event, the kernel delivers the line to the interrupt object the Device Manager minted, the
// service's interrupt thread wakes and calls into the interpreter, ACPICA dispatches to the handler
// that counts the press, and a caller parked in watch() is woken through the executor's own port.
//
// A deadlock anywhere in that would hang the service rather than answer, so this gives up after a
// while and fails instead of waiting for the harness to time the boot out. A failure that says
// which step is reached beats one that says the boot stopped.
static int watchAcpiPowerButton() {
#ifndef __x86_64__
  return 0;
#else
  // run.py attaches this fixture only for a headless test run, where it also watches the console
  // through QMP and can act on the marker below. A physical machine has nobody outside the guest
  // to synthesize a button press, so there is no event-path test to perform there.
  struct stat harness = {};
  if (stat("/Volumes/USBTEST/UsbFixture.txt", &harness)) {
    return 0;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  desktop::ChannelHandle devices;
  if (auto status = openService("devices", devices); status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI: opening \"devices\" failed with %ld.",
                            static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  desktop::ChannelHandle device;
  {
    desktop::base::rpc::Client transport(executor, devices,
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(openDevice(executor, registry, "firmware/0", device, failures));
    executor.run();
    transport.stop();
  }

  desktop::base::handleClose(devices);

  if (!device.isValid()) {
    // A machine with no ACPI has no firmware/0 and no events to wait for.
    return 0;
  }

  desktop::TimerHandle timer;
  if (desktop::base::timerCreate(&timer) != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI: there is no timer to give up with.");
    return 1;
  }

  desktop::base::rpc::Client transport(executor, device, desktop::rpc::Acpi::kInterfaceId);
  desktop::rpc::Acpi::Client firmware(transport);
  transport.start();

  bool answered = false;

  // Parked before the button is pressed, which is not required -- watch answers straight away for
  // an event that has already happened -- but is the order a caller would use and so the one worth
  // exercising.
  executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Acpi::Client &firmware,
                    bool &answered, int &failures) -> desktop::base::Task {
    auto request = firmware.watchRequest();
    request.setSeen(0);

    // Only now, because the harness presses the button when it reads this and there is no reason to
    // have it do so before there is anybody listening.
    desktop::base::logInfo("ACPI-EVENT power-button");

    auto told = co_await request.send();
    answered = true;

    if (!told.ok()) {
      desktop::base::logError("ACPI: watching for an event failed with %ld.",
                              static_cast<long>(told.status()));
      ++failures;
    } else if (told.results().getEvent() != ::Event::POWER_BUTTON) {
      desktop::base::logError("ACPI: the event was %u rather than the power button.",
                              static_cast<unsigned>(told.results().getEvent()));
      ++failures;
    } else {
      desktop::base::logInfo("ACPI: the power button arrived, %llu event(s) in.",
                             static_cast<unsigned long long>(told.results().getCount()));
    }

    executor.stop();
  }(executor, firmware, answered, failures));

  executor.spawn([](desktop::base::Executor &executor, desktop::TimerHandle timer, bool &answered,
                    int &failures) -> desktop::base::Task {
    co_await desktop::base::Awaitable(executor, timer);
    if (!answered) {
      desktop::base::logError("ACPI: no event arrived, so something between the line and the "
                              "interpreter is stuck.");
      ++failures;
      executor.stop();
    }
  }(executor, timer, answered, failures));

  // Generous, because what is being waited for crosses a process, three threads and an emulator.
  desktop::base::timerSet(timer, desktop::kSystemCallTimerRelative, 10000000, 0);

  executor.run();
  transport.stop();
  desktop::base::handleClose(timer);

  return failures ? 1 : 0;
#endif
}

static int useUsbHotplug() {
  struct stat usb = {};
  if (stat("/Volumes/USBTEST", &usb)) {
    return 0;
  }

  desktop::ChannelHandle deviceChannel;
  desktop::ChannelHandle volumeChannel;
  desktop::ChannelHandle vfsChannel;
  desktop::ChannelHandle loaderChannel;
  if ((openService("devices", deviceChannel) != desktop::SystemCallError::kSuccess) ||
      (openService("volumes", volumeChannel) != desktop::SystemCallError::kSuccess) ||
      (openService("vfs", vfsChannel) != desktop::SystemCallError::kSuccess) ||
      (openService("loader", loaderChannel) != desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  desktop::base::Executor executor;
  int failures = 0;
  desktop::base::rpc::Client deviceTransport(executor, deviceChannel,
                                             desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client devices(deviceTransport);
  desktop::base::rpc::Client volumeTransport(executor, volumeChannel,
                                             desktop::rpc::VolumeRegistry::kInterfaceId);
  desktop::rpc::VolumeRegistry::Client volumes(volumeTransport);
  desktop::base::rpc::Client vfsTransport(executor, vfsChannel, desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(vfsTransport);
  desktop::base::rpc::Client loaderTransport(executor, loaderChannel,
                                             desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(loaderTransport);
  deviceTransport.start();
  volumeTransport.start();
  vfsTransport.start();
  loaderTransport.start();
  executor.spawn(usbHotplugCaller(executor, devices, volumes, vfs, loader, failures));
  executor.run();
  deviceTransport.stop();
  volumeTransport.stop();
  vfsTransport.stop();
  loaderTransport.stop();
  desktop::base::handleClose(deviceChannel);
  desktop::base::handleClose(volumeChannel);
  desktop::base::handleClose(vfsChannel);
  desktop::base::handleClose(loaderChannel);
  return failures;
}

int main(int argc, char *argv[], char *[]) {
  if ((argc == 2) && !strcmp(argv[1], "--usb-stale-map")) {
    return usbStaleMappingChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--exhaust-memory")) {
    return exhaustMemoryChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--hung-up-streams")) {
    return hungUpStreamsChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--concurrent-fills")) {
    return concurrentFillsChild();
  }
  printf("Running system tests from %s.\n", argv[0]);
  debugf("Started with %d argument(s).\n", argc);

  if (auto result = runTest("RELRO protection", protectRelocations)) {
    return result;
  }

  if (auto result = runTest("allocator", useAllocator)) {
    return result;
  }

  if (auto result = runTest("memory information", useMemoryInfo)) {
    return result;
  }

  if (auto result = runTest("command line", useCommandLine)) {
    return result;
  }

  if (auto result = runTest("process memory information", useProcessMemoryInfo)) {
    return result;
  }

  if (auto result = runTest("process list", useProcessList)) {
    return result;
  }

  if (auto result = runTest("processor time", useProcessorTime)) {
    return result;
  }

  if (auto result = runTest("statistics", useStats)) {
    return result;
  }

  if (auto result = runTest("allocator information", useAllocatorInfo)) {
    return result;
  }

  timespec now;
  if (clock_gettime(CLOCK_REALTIME, &now)) {
    desktop::base::logError("clock_gettime failed with errno %d.", errno);
    printf("Tests failed while reading the clock.\n");
    return 1;
  }

  timespec since;
  clock_gettime(CLOCK_MONOTONIC, &since);
  debugf("%lld seconds since the epoch, %lld since boot.\n", static_cast<long long>(now.tv_sec),
         static_cast<long long>(since.tv_sec));

  // Three handles that name nothing. What is being checked is that the call refuses them rather
  // than acting on whatever the value happens to index: zero, which a caller who never initialised
  // the value passes; a well formed handle for generation one of the last slot there can be, which
  // the table would have to be full to have reached; and a value too wide to be a handle at all.
  // All three are kBadFile, which is EBADF, which is 9.
  //
  // The last slot rather than the first, which the C library's reservation occupies: a handle that
  // names nothing has to be one nothing will fill, and slot zero goes to whatever a process opens
  // first.
  debugf("Closing handles named nothing: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0))),
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0x1ffff))),
         static_cast<long>(desktop::base::handleClose(desktop::Handle(0x100000000))));

  if (auto result = runTest("useMemory", useMemory)) {
    return result;
  }

  if (auto result = runTest("mapAnonymousMemory", mapAnonymousMemory)) {
    return result;
  }

  if (auto result = runTest("protectMemory", protectMemory)) {
    return result;
  }

  if (auto result = runTest("usePagesets", usePagesets)) {
    return result;
  }

  if (auto result = runTest("usePager", usePager)) {
    return result;
  }

  // After the calls it wraps and before everything else, so that a failure here is read as the
  // wrappers rather than as whatever they were pointed at.
  if (auto result = runTest("useObjects", useObjects)) {
    return result;
  }

  if (auto result = runTest("useHandleRights", useHandleRights)) {
    return result;
  }

  if (auto result = runTest("useReservedHandles", useReservedHandles)) {
    return result;
  }

  if (auto result = runTest("readBootArchive", readBootArchive)) {
    return result;
  }

  if (auto result = runTest("readDeviceTable", readDeviceTable)) {
    return result;
  }

  if (auto result = runTest("createChildProcess", createChildProcess)) {
    return result;
  }

  if (auto result = runTest("exitChildProcess", exitChildProcess)) {
    return result;
  }

  if (auto result = runTest("terminateChildProcess", terminateChildProcess)) {
    return result;
  }

  if (auto result = runTest("churnProcesses", churnProcesses)) {
    return result;
  }

  if (auto result = runTest("usePort", usePort)) {
    return result;
  }

  if (auto result = runTest("useChannel", useChannel)) {
    return result;
  }

  if (auto result = runTest("useBindings", useBindings)) {
    return result;
  }

  if (auto result = runTest("useTimers", useTimers)) {
    return result;
  }

  if (auto result = runTest("useFutexes", useFutexes)) {
    return result;
  }

#ifdef __x86_64__
  if (auto result = runTest("useExtendedState", useExtendedState)) {
    return result;
  }
#endif

  if (auto result = runTest("useThreads", useThreads)) {
    return result;
  }

  if (auto result = runTest("useExecutor", useExecutor)) {
    return result;
  }

  if (auto result = runTest("useRpcEnvelope", useRpcEnvelope)) {
    return result;
  }

  if (auto result = runTest("useRpc", useRpc)) {
    return result;
  }

  if (auto result = runTest("useRpcNonsense", useRpcNonsense)) {
    return result;
  }

  // Last of the system exercises, because they are the only ones that need something outside this
  // process to answer: everything above holds both ends of whatever it is testing.
  //
  // The namespace comes first because it is what everything below is reached through, and because
  // this program is already proof that the handover happened: the Loader mounts /Desktop and adopts
  // its catalog before it starts anything, so an image running at all came off the volume.
  if (auto result = runTest("useNamespace", useNamespace)) {
    return result;
  }

  // And writing through it, which is the same namespace and the one volume on this machine that
  // allows it.
  if (auto result = runTest("useWritableFiles", useWritableFiles)) {
    return result;
  }

  if (auto result = runTest("watchesDirectories", watchesDirectories)) {
    return result;
  }

  if (auto result = runTest("followsPaths", followsPaths)) {
    return result;
  }

  if (auto result = runTest("useStandardFilesystem", useStandardFilesystem)) {
    return result;
  }

  // After the Loader has been asked to start a program and before anything is asked of the system
  // volume, because opening an object is the same walk a launch makes and this is where a failure
  // reads as that rather than as whatever came next.
  if (auto result = runTest("runtime objects", desktop::testRuntimeObjects)) {
    return result;
  }

  if (auto result = runTest("useLoader", useLoader)) {
    return result;
  }

  if (auto result = runTest("useServices", useServices)) {
    return result;
  }

  if (auto result = runTest("useRedirection", useRedirection)) {
    return result;
  }

  if (auto result = runTest("useStreamHangup", useStreamHangup)) {
    return result;
  }

  if (auto result = runTest("useZsh", useZsh)) {
    return result;
  }

  if (auto result = runTest("useZle", useZle)) {
    return result;
  }

  if (auto result = runTest("useToybox", useToybox)) {
    return result;
  }

  if (auto result = runTest("useStatsUtilities", useStatsUtilities)) {
    return result;
  }

  if (auto result = runTest("useSettingsCommand", useSettingsCommand)) {
    return result;
  }

  if (auto result = runTest("followsSettings", followsSettings)) {
    return result;
  }

  if (auto result = runTest("usePython", usePython)) {
    return result;
  }

  if (auto result = runTest("useInputRedirection", useInputRedirection)) {
    return result;
  }

  if (auto result = runTest("useConsoleInput", useConsoleInput)) {
    return result;
  }

  if (auto result = runTest("useConsoleModes", useConsoleModes)) {
    return result;
  }

  if (auto result = runTest("useConsoleEscapes", useConsoleEscapes)) {
    return result;
  }

  if (auto result = runTest("useLogging", useLogging)) {
    return result;
  }

  if (auto result = runTest("tracing", useTracing)) {
    return result;
  }

  if (auto result = runTest("kernel tracing", useKernelTracing)) {
    return result;
  }

  if (auto result = runTest("launch benchmark", benchmarkLaunch)) {
    return result;
  }

  if (auto result = runTest("useDevices", useDevices)) {
    return result;
  }

  if (auto result = runTest("firmwareFramebufferPixels", firmwareFramebufferPixels)) {
    return result;
  }

  if (auto result = runTest("useDisplay", useDisplay)) {
    return result;
  }

  if (auto result = runTest("readHidReports", readHidReports)) {
    return result;
  }

  if (auto result = runTest("usePointer", usePointer)) {
    return result;
  }

  if (auto result = runTest("useWindows", useWindows)) {
    return result;
  }

  if (auto result = runTest("useVolumes", useVolumes)) {
    return result;
  }

  if (auto result = runTest("readsConcurrentFills", readsConcurrentFills)) {
    return result;
  }

  if (auto result = runTest("useFileSystem", useFileSystem)) {
    return result;
  }

  if (auto result = runTest("flushesEveryVolume", flushesEveryVolume)) {
    return result;
  }

  if (auto result = runTest("refusesToEndPrograms", refusesToEndPrograms)) {
    return result;
  }

  // After the namespace, because this is the namespace reached through the C library rather than
  // through its own interface.
  if (auto result = runTest("useSnapshots", useSnapshots)) {
    return result;
  }

  if (auto result = runTest("usePosixFiles", usePosixFiles)) {
    return result;
  }

  // And writing through it, which is the same descriptors in the other direction.
  if (auto result = runTest("usePosixWrites", usePosixWrites)) {
    return result;
  }

  // And the table those descriptors live in, which is what a shell redirects through.
  if (auto result = runTest("usePosixDescriptors", usePosixDescriptors)) {
    return result;
  }

  // And what a program raises at itself, which reaches the same table from inside a handler.
  if (auto result = runTest("useSignals", useSignals)) {
    return result;
  }

  if (auto result = runTest("useStandardLibrary", useStandardLibrary)) {
    return result;
  }

  if (auto result = runTest("useUsbHotplug", useUsbHotplug)) {
    return result;
  }

  if (auto result = runTest("evaluateAcpiObject", evaluateAcpiObject)) {
    return result;
  }

  if (auto result = runTest("readAcpiBatteries", readAcpiBatteries)) {
    return result;
  }

  if (auto result = runTest("useShell", useShell)) {
    return result;
  }

  if (auto result = runTest("watchAcpiPowerButton", watchAcpiPowerButton)) {
    return result;
  }

  if (auto result = runTest("offersVolatileMemory", offersVolatileMemory)) {
    return result;
  }

  // Last, because these two are what drop the file cache and end a process, and nothing after them
  // should have to allow for either. Neither takes the machine's memory away from anything else:
  // one pretends the memory is gone and the other bounds a process of its own.
  if (auto result = runTest("purgesVolatileUnderPressure", purgesVolatileUnderPressure)) {
    return result;
  }

  if (auto result = runTest("endsAProcessOverItsLimit", endsAProcessOverItsLimit)) {
    return result;
  }

  // Everything traced during the run, on its way out. Nothing on a kernel trace path flushes and a
  // program's own buffer drains only when it fills, so without this the last of both is whatever
  // was still buffered when the machine stopped. A `trace` program is what would do this in a
  // production build; here the suite is the only thing running.
  desktop::base::traceFlush();
  desktop::base::traceFlushKernel();

  auto ending = endingRequested();

  // Said before the success line, so that the harness has set its expectation before that line can
  // match. A run that ends in a stop is not over when the suite passes; it is over when the machine
  // is gone, and only the harness can see that.
  if (ending != "none") {
    desktop::base::logInfo("POWER-STOP requested");
  }

  desktop::base::logInfo("All system tests passed.");
  printf("All system tests passed.\n");

  if (ending != "none") {
    // Does not come back when it works, which is what the harness asserts.
    stopMachine(ending == "restart");
    return 1;
  }

  // What the tests were for: everything above is proof that the shell has a system to run on, and
  // this is somebody sitting down in front of it.
  startShell();
  return 0;
}
