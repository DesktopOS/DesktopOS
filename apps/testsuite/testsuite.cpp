#include "../../drivers/firmwarefb/pixels.h"
/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System test program
 *   Desktop Core Program
 **********************************************************/
#include "children.h"
#include <base/channel.h>
#include <base/clock.h>
#include <base/commandline.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/files.h>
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
#include <base/publisher.h>
#include <base/system/futex.h>
#include <base/system/object.h>
#include <base/system/system.h>
#include <base/system/timer.h>
#include <base/system/trace.h>
#include <base/thread.h>
#include <base/timer.h>
#include <base/trace.h>
#include <base/vfs.h>
// For the declaration of main. A program cannot simply define one; see the comment there.
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/envelope.h>
#include <base/rpc/server.h>
#include <base/spawn.h>
#include <base/stats.h>
#include <base/suspend.h>
#include <base/system/debug.h>
#include <base/system/process.h>
#include <base/system/random.h>
#include <base/system/thread.h>
#ifdef __x86_64__
#include <base/system/numbers.h>
#endif
#include <base/vmar.h>
// For MemoryPermissions and MemoryCache, which the mapping request carries as numbers.
#include "../../drivers/hid/report.h"
#include "../../services/compositor/frame.h"
#include "../../services/terminal/escape.h"
#include "../../services/terminal/input.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <block.capnp.h>
#include <block.rpc.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <desktop/boot_archive.h>
#include <desktop/device_table.h>
#include <desktop/types.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <dirent.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <dlfcn.h>
#include <entropy.capnp.h>
#include <entropy.rpc.h>
#include <errno.h>
#include <fcntl.h>
#include <terminal.capnp.h>
#include <terminal.rpc.h>
#ifdef __x86_64__
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#endif
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gpu/native.h>
#include <grp.h>
#include <icons/cursors.h>
#include <iostream>
#include <iterator>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <malloc.h>
#include <mutex>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
#include <poll.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <pthread.h>
#include <pwd.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/json.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <signal.h>
#include <skia/fonts.h>
#include <spawn.h>
#include <sqlite3.h>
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
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <termios.h>
#include <testservice.capnp.h>
#include <testservice.rpc.h>
#include <thread>
#include <time.h>
#include <typeinfo>
#include <ui/fonts.h>
#include <ui/host.h>
#include <ui/launcher/menu.h>
#include <ui/popup.h>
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
#include <window/keymap.h>
#include <window/window.h>

namespace desktop {
int testWindowPresentation();
int testRuntimeObjects();
int testEvents();
int testChannelCall();
int testHandleInfo();
int testSignals();
int exceptionChild(const char *mode);
int testExceptions();
int testRpcHandleCleanup();
int testPoll();
int testEpoll();
int testLocalSockets();
int localSocketChild();
int testGraphite(bool accelerated);
int testSharedImage();
int testGpuDevices(bool accelerated);
int testGpuThreads(bool accelerated);
int testAmdGpuNative();
int testAmdGpuPresentation(uint32_t width, uint32_t height);
} // namespace desktop

// System integration tests, running in a dynamically linked process built by Loader.
// Failures and suite results use the captured debug console.

// The checks report far more than someone watching a test run needs. That detail is available with
// the test's debug logging enabled, without turning normal output into a transcript of every system
// call. debugf messages carry their own newline, which is removed before passing the message to the
// logger.
static void debugf(const char *format, ...) __attribute__((format(printf, 1, 2)));

// The build's scratch data volume is found by the identity in its boot settings. A physical PC
// can also have a persistent volume labeled Data, so its mount point need not be /Volumes/Data.
static std::string testDataRoot;
static std::string testDataSource;

static std::string onTestData(std::string_view suffix) {
  return testDataRoot + std::string(suffix);
}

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

// The deadline for a wait of `timeout` microseconds: none for -1, and one already passed for zero.
static uint64_t deadlineIn(int64_t timeout) {
  if (timeout < 0) {
    return desktop::kDeadlineNever;
  }
  if (!timeout) {
    return 0;
  }
  return desktop::base::systemDeadline(
      desktop::base::deadlineAfter(std::chrono::microseconds(timeout)));
}

// The calling process's ID and its creator's, as getpid and getppid report them.
static void processIds(uint64_t &id, uint64_t &parentId) {
  desktop::ObjectInfo self;
  desktop::base::check(desktop::base::objectInfo(desktop::kCurrentProcess, &self));
  id = self.id;
  parentId = self.process.parentId;
}

// Storage the linker places in PT_GNU_RELRO, which is writable while the loader applies relocations
// and must be read-only by the time main runs. Naming the section explicitly makes this a direct
// test of that contract rather than depending on which variables the toolchain happens to put
// there.
[[gnu::used, gnu::section(".data.rel.ro")]] static size_t RelroProbe = 0x52454c524f;

static int protectRelocations() {
  const char output[] = "A write through a RELRO address must fail.\n";
  auto destination = reinterpret_cast<size_t *>(&RelroProbe);
  auto result = desktop::base::debugWrite(output, sizeof(output) - 1, destination);

  debugf("Writing through RELRO: %ld (expected %ld).\n", static_cast<long>(result),
         desktop::SystemCallError::kFault);
  return result == desktop::SystemCallError::kFault ? 0 : 1;
}

// Exercises reservations and the memory allocated from them.
//
// None of it is backed until read or written: vmarAlloc records what the addresses are for, and the
// page fault handler produces the pages. So the first read below runs the demand path and must see
// zeros, which the C library relies on for a thread control block it reads before writing.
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

  // A reservation in this program's own address space. The handle must be closed: the one
  // processVmar returns belongs to the base library, but this one does not.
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
  error = desktop::base::vmarAlloc(vmar, 0, kRegionSize, desktop::MemoryPermissions::kReadWrite,
                                   &start);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("vmarAlloc failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Read before write. Nothing is mapped yet, so this is a page fault the kernel resolves, and the
  // value proves the page is fresh rather than someone's old contents.
  auto memory = reinterpret_cast<unsigned char *>(start);
  debugf("Allocated %p, which reads as %u before anything writes to it.\n",
         reinterpret_cast<void *>(start), memory[0]);

  strcpy(reinterpret_cast<char *>(memory + kPageSize), "Written to demand paged memory.");
  debugf("%s\n", reinterpret_cast<char *>(memory + kPageSize));

  // Allocating over already-allocated memory is not an error and does not disturb it: existing
  // pages are skipped rather than replaced, as the second page still holding its string shows.
  uintptr_t again = 0;
  error = desktop::base::vmarAlloc(vmar, start + kPageSize, kRegionSize,
                                   desktop::MemoryPermissions::kReadWrite, &again);
  debugf("Allocating across what is already there: %ld, at %p, which still says \"%s\".\n",
         static_cast<long>(error), reinterpret_cast<void *>(again),
         reinterpret_cast<char *>(memory + kPageSize));

  // A start outside the reservation is kOutOfBounds (ERANGE, 34); one not page-aligned is kInvalid
  // (EINVAL, 22).
  uintptr_t rejected = 0;
  debugf("Allocating outside the reservation: %ld. Unaligned: %ld.\n",
         static_cast<long>(desktop::base::vmarAlloc(vmar, reserved + (1 << 20), kPageSize,
                                                    desktop::MemoryPermissions::kReadWrite,
                                                    &rejected)),
         static_cast<long>(desktop::base::vmarAlloc(
             vmar, start + 1, kPageSize, desktop::MemoryPermissions::kReadWrite, &rejected)));

  // Protection belongs to the allocation from the start and is its permanent ceiling. A kernel
  // write through a read-only address is refused, and neither it nor an inaccessible allocation can
  // later be raised above its initial protection.
  uintptr_t readOnly = 0;
  error = desktop::base::vmarAlloc(vmar, reserved + 32 * kPageSize, kPageSize,
                                   desktop::MemoryPermissions::kRead, &readOnly);
  const char protectedMessage[] = "This must not be written into read-only memory.\n";
  auto readOnlyWrite = desktop::base::debugWrite(protectedMessage, sizeof(protectedMessage) - 1,
                                                 reinterpret_cast<size_t *>(readOnly));
  auto readOnlyRaise =
      desktop::base::vmarProtect(vmar, readOnly, kPageSize, desktop::MemoryPermissions::kReadWrite);

  uintptr_t inaccessible = 0;
  auto noAccess = desktop::base::vmarAlloc(vmar, reserved + 33 * kPageSize, kPageSize,
                                           desktop::MemoryPermissions::kNoAccess, &inaccessible);
  size_t inaccessibleRead = 0;
  auto refusedRead =
      desktop::base::debugWrite(reinterpret_cast<void *>(inaccessible), 1, &inaccessibleRead);
  auto noAccessRaise =
      desktop::base::vmarProtect(vmar, inaccessible, kPageSize, desktop::MemoryPermissions::kRead);

  if ((error != desktop::SystemCallError::kSuccess) ||
      (readOnlyWrite != desktop::SystemCallError::kFault) ||
      (readOnlyRaise != desktop::SystemCallError::kAccessDenied) ||
      (noAccess != desktop::SystemCallError::kSuccess) ||
      (refusedRead != desktop::SystemCallError::kFault) ||
      (noAccessRaise != desktop::SystemCallError::kAccessDenied) ||
      (desktop::base::vmarAlloc(vmar, reserved + 34 * kPageSize, kPageSize,
                                static_cast<desktop::MemoryPermissions>(-1),
                                &rejected) != desktop::SystemCallError::kInvalid)) {
    debugf("Creating protected allocations failed: %ld, %ld, %ld, %ld, %ld, %ld.\n",
           static_cast<long>(error), static_cast<long>(readOnlyWrite),
           static_cast<long>(readOnlyRaise), static_cast<long>(noAccess),
           static_cast<long>(refusedRead), static_cast<long>(noAccessRaise));
    return 1;
  }

  // kNoAccess grants no access to memory, so a VMAR handle with only kAlloc can create it. The same
  // handle cannot create a readable mapping.
  desktop::VmarHandle allocator;
  error = desktop::base::handleDuplicate(vmar, desktop::VmarRights::kAlloc, &allocator);
  uintptr_t guard = 0;
  auto guardResult = error == desktop::SystemCallError::kSuccess
                         ? desktop::base::vmarAlloc(allocator, reserved + 35 * kPageSize, kPageSize,
                                                    desktop::MemoryPermissions::kNoAccess, &guard)
                         : error;
  auto readableResult = desktop::base::vmarAlloc(allocator, reserved + 36 * kPageSize, kPageSize,
                                                 desktop::MemoryPermissions::kRead, &rejected);
  if ((guardResult != desktop::SystemCallError::kSuccess) ||
      (readableResult != desktop::SystemCallError::kAccessDenied)) {
    debugf("Allocating through an alloc-only VMAR failed: %ld, %ld.\n",
           static_cast<long>(guardResult), static_cast<long>(readableResult));
    return 1;
  }
  desktop::base::handleClose(allocator);

  // A pointer to untouched memory, passed to the kernel as a result location. The kernel accesses
  // user memory through its own mapping of the page rather than this address space, so it must take
  // the fault the program would have taken; otherwise the page is unmapped and the call fails with
  // EFAULT.
  auto written = reinterpret_cast<size_t *>(start + 2 * kPageSize);
  const char message[] = "A result written into a page nothing has touched.\n";
  error = desktop::base::debugWrite(message, sizeof(message) - 1, written);
  debugf("Writing through an untouched page: %ld, %llu bytes.\n", static_cast<long>(error),
         static_cast<unsigned long long>(*written));

  // Releasing returns the addresses as well as the pages, so the next allocation of the same size
  // lands in the same place.
  debugf("Releasing it: %ld.\n",
         static_cast<long>(desktop::base::vmarFree(vmar, start, 5 * kPageSize)));

  uintptr_t reused = 0;
  error = desktop::base::vmarAlloc(vmar, 0, kRegionSize, desktop::MemoryPermissions::kReadWrite,
                                   &reused);
  debugf("Allocating again: %ld, at %p, which is %s the first address.\n", static_cast<long>(error),
         reinterpret_cast<void *>(reused), (reused == start) ? "the same as" : "different from");

  // The page is zero again, since releasing it freed the page behind it.
  debugf("It reads as %u.\n", *reinterpret_cast<unsigned char *>(reused));

  debugf("Closing the reservation: %ld.\n", static_cast<long>(desktop::base::handleClose(vmar)));

  // The handle was the only reference to the reservation, so both it and the memory allocated from
  // it are gone. Touching that memory would kill this thread, which is correct but not worth
  // demonstrating here.
  debugf("Allocating from the closed reservation: %ld.\n",
         static_cast<long>(desktop::base::vmarAlloc(
             vmar, 0, kPageSize, desktop::MemoryPermissions::kReadWrite, &rejected)));

  return 0;
}

// The system's reports about its own memory.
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

  // The kernel keeps its own address space and never releases all of it, so this is never zero and
  // never exceeds the total.
  failures += !info.kernelPages;
  failures += info.kernelPages > info.totalPages;

  // The parts add up to the kernel's total. Every part but the device tables is in use by the time
  // anything runs: the heap and stacks by every thread, and page tables by the pool they map. The
  // boot reservation holds at least the kernel image.
  failures += info.kernelPages != (info.kernelHeapPages + info.kernelStackPages +
                                   info.kernelTablePages + info.kernelDevicePages);
  failures += !info.kernelHeapPages;
  failures += !info.kernelHeapBytesInUse;
  failures += !info.kernelStackPages;
  failures += !info.kernelTablePages;
  failures += !info.reservedPages;
  failures += info.reservedPages > info.totalPages;

  // Compressed memory and its storage. Neither can exceed the machine's memory, and storage never
  // exceeds the compressed amount: a store page holds at least two pages' worth by construction,
  // since the largest size class is the largest that fits twice.
  failures += info.compressedPages > info.totalPages;
  failures += info.storePages > info.totalPages;
  failures += info.storePages > info.compressedPages;

  // The out pointer is checked for writability before anything is written through it, so a bad one
  // is rejected rather than partially written.
  failures += desktop::base::systemMemoryInfo(nullptr) != desktop::SystemCallError::kFault;

  return failures;
}

// The kernel command line the boot loader passed, which is how someone other than the author
// configures a run.
static int useCommandLine() {
  int failures = 0;

  // A capacity of zero asks for the size, which counts the terminator.
  size_t length = 0;
  if (auto error = desktop::base::systemCommandLine(nullptr, &length);
      error != desktop::SystemCallError::kBufferTooSmall) {
    debugf("systemCommandLine failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  std::string line(length, '\0');
  size_t reported = length;
  if (auto error = desktop::base::systemCommandLine(line.data(), &reported);
      error != desktop::SystemCallError::kSuccess) {
    debugf("systemCommandLine failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  // The whole line, terminated, and the same size the previous call reported.
  failures += reported != length;
  failures += strlen(line.c_str()) + 1 != length;
  line.resize(length - 1);

  desktop::base::logInfo("The command line is \"%s\".", line.c_str());

  // A buffer one byte too small receives nothing, and the count still gives the size needed.
  {
    std::string narrow(length - 1, '\x7f');
    reported = narrow.size();
    failures += desktop::base::systemCommandLine(narrow.data(), &reported) !=
                desktop::SystemCallError::kBufferTooSmall;
    failures += reported != length;
    failures += narrow.find_first_not_of('\x7f') != std::string::npos;
  }

  // The count is checked for writability before anything is written through it, so a bad one is
  // rejected rather than partially written.
  failures +=
      desktop::base::systemCommandLine(nullptr, nullptr) != desktop::SystemCallError::kFault;

  return failures;
}

static std::string bootOption(const char *name, const char *fallback);

// With keeplog=<path> the Logger writes the kernel's log at that path, and logSync waits until this
// program's own lines are in it. Without a path logSync returns at once. Either way the kernel's
// copy is only for programs granted read-log, which this is not.
static int useKeptLog() {
  int failures = 0;

  char byte = 0;
  uint64_t start = 0;
  size_t copied = 1;
  failures += desktop::base::debugLogRead(desktop::base::systemHandle(), 0, &byte, &copied,
                                          &start) == desktop::SystemCallError::kSuccess;

  // A line the log cannot already hold, and nothing to look for if this boot's level drops it.
  if (!desktop::base::logEnabled(desktop::base::LogLevel::kInfo)) {
    return failures;
  }

  uint64_t unique = 0;
  desktop::base::randomRead(&unique, sizeof(unique), desktop::kDeadlineNever);
  char marker[64];
  snprintf(marker, sizeof(marker), "Kept-log marker %016llx",
           static_cast<unsigned long long>(unique));
  desktop::base::logInfo("%s.", marker);
  desktop::base::logSync();

  // Playback and other background workers share the process's Logger client. Concurrent syncs
  // must serialize its executor, and must fence each worker's preceding line on that channel.
  std::atomic<bool> begin = false;
  std::array<std::thread, 4> writers;
  for (unsigned index = 0; index < writers.size(); ++index) {
    writers[index] = std::thread([&, index] {
      while (!begin.load())
        std::this_thread::yield();
      desktop::base::logInfo("%s worker %u.", marker, index);
      desktop::base::logSync();
    });
  }
  begin = true;
  for (auto &writer : writers)
    writer.join();

  auto requested = desktop::base::commandLineOption("keeplog");
  if (!requested || requested->empty()) {
    return failures;
  }

  const auto &path = *requested;
  auto *file = fopen(path.c_str(), "r");
  if (!file) {
    debugf("  opening %s failed (%d).\n", path.c_str(), errno);
    return failures + 1;
  }

  std::string text;
  char buffer[4096];
  size_t count = 0;
  while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0) {
    text.append(buffer, count);
  }
  fclose(file);

  if (text.find(marker) == std::string::npos) {
    debugf("  %s does not hold the line logged before logSync.\n", path.c_str());
    ++failures;
  }
  for (unsigned index = 0; index < writers.size(); ++index) {
    auto line = std::string(marker) + " worker " + std::to_string(index) + ".";
    if (text.find(line) == std::string::npos) {
      debugf("  %s does not hold the line synced by worker %u.\n", path.c_str(), index);
      ++failures;
    }
  }

  return failures;
}

// Creates and fills a pageset with a recognizable pattern. Reuses the reservation on subsequent
// calls so the caller can release all mappings together.
static desktop::SystemCallError makeFilledPageset(size_t pages, char pattern,
                                                  desktop::PagesetHandle *pageset,
                                                  desktop::VmarHandle *vmar, uintptr_t *at,
                                                  desktop::VmarHandle existing = {}) {
  constexpr size_t kPageSize = 0x1000;
  auto extent = pages * kPageSize;

  auto error = desktop::base::pagesetCreate(extent, 0, pageset);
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
  request.protection = desktop::MemoryPermissions::kReadWrite;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = *pageset;

  error = desktop::base::vmarMap(&request, at);
  if (error != desktop::SystemCallError::kSuccess) {
    return error;
  }

  // Every page, since an unwritten page has no pattern to lose.
  auto bytes = reinterpret_cast<volatile char *>(*at);
  for (size_t page = 0; page < pages; ++page) {
    bytes[page * kPageSize] = pattern;
  }

  return desktop::SystemCallError::kSuccess;
}

// Discarding part of an anonymous pageset, as an in-memory file that shrank does: the discarded
// pages read as zeroes and can be written again through the same mapping, the rest keep what was
// written, and a handle without kWrite is refused.
static int discardsPagesetPages() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 4;
  constexpr char kPattern = 0x3c;

  debugf("Discarding pageset pages:\n");
  int failures = 0;

  desktop::PagesetHandle pages;
  desktop::VmarHandle vmar;
  uintptr_t at = 0;
  auto built = makeFilledPageset(kPages, kPattern, &pages, &vmar, &at);
  if (built != desktop::SystemCallError::kSuccess) {
    debugf("  building the pageset failed with %ld.\n", static_cast<long>(built));
    return 1;
  }

  // The middle two pages.
  auto discarded = desktop::base::pagesetDiscard(pages, kPageSize, 2 * kPageSize);
  if (discarded != desktop::SystemCallError::kSuccess) {
    debugf("  pagesetDiscard failed with %ld.\n", static_cast<long>(discarded));
    ++failures;
  }

  auto bytes = reinterpret_cast<volatile char *>(at);
  for (size_t page = 0; page < kPages; ++page) {
    auto wanted = ((page == 1) || (page == 2)) ? char{0} : kPattern;
    if (bytes[page * kPageSize] != wanted) {
      debugf("  page %zu read %d after the discard, not %d.\n", page, bytes[page * kPageSize],
             wanted);
      ++failures;
    }
  }

  // The mapping survives: a store produces a fresh page where the discarded one was.
  bytes[kPageSize] = kPattern;
  failures += bytes[kPageSize] != kPattern;

  // Not page-aligned, and past the end.
  failures +=
      desktop::base::pagesetDiscard(pages, 1, kPageSize) == desktop::SystemCallError::kSuccess;
  failures += desktop::base::pagesetDiscard(pages, kPages * kPageSize, kPageSize) ==
              desktop::SystemCallError::kSuccess;

  // A reader may not change what the pages hold.
  desktop::PagesetHandle reader;
  failures += desktop::base::handleDuplicate(pages, desktop::PagesetRights::kRead, &reader) !=
              desktop::SystemCallError::kSuccess;
  if (desktop::base::pagesetDiscard(reader, 0, kPageSize) !=
      desktop::SystemCallError::kAccessDenied) {
    debugf("  a handle without kWrite discarded pages.\n");
    ++failures;
  }

  failures += bytes[0] != kPattern;
  failures += desktop::base::handleClose(reader) != desktop::SystemCallError::kSuccess;
  failures +=
      desktop::base::vmarFree(vmar, at, kPages * kPageSize) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(vmar) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(pages) != desktop::SystemCallError::kSuccess;

  if (failures) {
    debugf("  %d failure(s).\n", failures);
  }
  return failures;
}

// The pages charged to this process for its pagesets, resident and compressed. Summed, since the
// background sweep may compress some between two readings, which moves pages between the two
// counts without changing the total.
static bool pagesetChargeOf(desktop::ProcessHandle process, uint64_t &pages) {
  desktop::ProcessMemoryInfo info = {};
  if (desktop::base::processMemoryInfo(process, &info) != desktop::SystemCallError::kSuccess) {
    return false;
  }

  pages = info.pagesetPages + info.pagesetCompressedPages;
  return true;
}

// A pageset's pages are charged to the process that created it, whoever touches them, and leave
// the charge as they are discarded and as the pageset goes. See "Pageset charges" in
// kernel/memory/memory.md.
//
// Other threads of this process may create pagesets meanwhile (a log buffer, a stream), so each
// change is checked up to three times, and one attempt that sees exactly the pageset's pages is
// enough: a stray pageset moves one reading, while a counting mistake shows in every attempt.
static int chargesPagesetsToTheirCreator() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 64;
  constexpr size_t kDiscarded = 16;
  constexpr int kAttempts = 3;

  debugf("Charging pagesets to their creator:\n");
  int failures = 0;
  auto counted = false;

  for (int attempt = 0; (attempt < kAttempts) && !counted && !failures; ++attempt) {
    uint64_t before = 0;
    uint64_t filled = 0;
    uint64_t discarded = 0;
    uint64_t after = 0;
    failures += !pagesetChargeOf(desktop::kCurrentProcess, before);

    desktop::PagesetHandle pages;
    desktop::VmarHandle vmar;
    uintptr_t at = 0;
    if (auto built = makeFilledPageset(kPages, 0x2b, &pages, &vmar, &at);
        built != desktop::SystemCallError::kSuccess) {
      debugf("  building the pageset failed with %ld.\n", static_cast<long>(built));
      return failures + 1;
    }

    failures += !pagesetChargeOf(desktop::kCurrentProcess, filled);
    failures += desktop::base::pagesetDiscard(pages, 0, kDiscarded * kPageSize) !=
                desktop::SystemCallError::kSuccess;
    failures += !pagesetChargeOf(desktop::kCurrentProcess, discarded);

    failures +=
        desktop::base::vmarFree(vmar, at, kPages * kPageSize) != desktop::SystemCallError::kSuccess;
    failures += desktop::base::handleClose(vmar) != desktop::SystemCallError::kSuccess;
    failures += desktop::base::handleClose(pages) != desktop::SystemCallError::kSuccess;
    failures += !pagesetChargeOf(desktop::kCurrentProcess, after);

    counted =
        (filled == before + kPages) && (discarded == filled - kDiscarded) && (after == before);
    if (!counted) {
      debugf("  attempt %d: the charge went from %llu to %llu with %zu page(s) touched, to %llu "
             "with %zu discarded, and to %llu once closed.\n",
             attempt + 1, static_cast<unsigned long long>(before),
             static_cast<unsigned long long>(filled), kPages,
             static_cast<unsigned long long>(discarded), kDiscarded,
             static_cast<unsigned long long>(after));
    }
  }

  if (!counted) {
    debugf("  no attempt counted the pageset's pages exactly.\n");
    ++failures;
  }

  return failures;
}

// pagesetCharge: a pageset's charge moves to a process whose handle carries kCharge, only from the
// process paying for it, and comes back to this process, the oldest surviving mapper, once that
// process is gone. The other process is an empty one from processCreate, which never runs: its
// account closes when its last handle does.
//
// Checked up to three times, as in chargesPagesetsToTheirCreator, since other threads of this
// process may create pagesets meanwhile.
static int chargesPagesetsToAnotherProcess() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 32;
  constexpr int kAttempts = 3;

  debugf("Charging pagesets to another process:\n");
  int failures = 0;
  auto counted = false;

  for (int attempt = 0; (attempt < kAttempts) && !counted && !failures; ++attempt) {
    desktop::PagesetHandle pages;
    desktop::VmarHandle vmar;
    uintptr_t at = 0;
    if (auto built = makeFilledPageset(kPages, 0x6e, &pages, &vmar, &at);
        built != desktop::SystemCallError::kSuccess) {
      debugf("  building the pageset failed with %ld.\n", static_cast<long>(built));
      return failures + 1;
    }

    constexpr char kName[] = "ChargeTest";
    desktop::ProcessHandle child;
    desktop::AddressSpaceHandle space;
    if (desktop::base::processCreate(kName, sizeof(kName) - 1, nullptr, 0, &child, &space) !=
        desktop::SystemCallError::kSuccess) {
      debugf("  processCreate failed.\n");
      return failures + 1;
    }

    // Without kCharge the other process has not agreed to pay.
    desktop::ProcessHandle observer;
    failures += desktop::base::handleDuplicate(child, desktop::ProcessRights::kObserve,
                                               &observer) != desktop::SystemCallError::kSuccess;
    if (desktop::base::pagesetCharge(pages, observer) != desktop::SystemCallError::kAccessDenied) {
      debugf("  a charge moved to a process handle without kCharge.\n");
      ++failures;
    }

    uint64_t before = 0;
    uint64_t moved = 0;
    uint64_t childCharge = 0;
    uint64_t returned = 0;
    failures += !pagesetChargeOf(desktop::kCurrentProcess, before);
    failures += desktop::base::pagesetCharge(pages, child) != desktop::SystemCallError::kSuccess;
    failures += !pagesetChargeOf(desktop::kCurrentProcess, moved);
    failures += !pagesetChargeOf(observer, childCharge);

    // Only the payer may pass it on, and this process no longer pays.
    if (desktop::base::pagesetCharge(pages, desktop::kCurrentProcess) !=
        desktop::SystemCallError::kAccessDenied) {
      debugf("  a process that does not pay for a pageset moved its charge.\n");
      ++failures;
    }

    // Ending the other process leaves this one the only mapper, so the charge comes back.
    failures += desktop::base::handleClose(observer) != desktop::SystemCallError::kSuccess;
    failures += desktop::base::handleClose(child) != desktop::SystemCallError::kSuccess;
    failures += desktop::base::handleClose(space) != desktop::SystemCallError::kSuccess;
    failures += !pagesetChargeOf(desktop::kCurrentProcess, returned);

    failures +=
        desktop::base::vmarFree(vmar, at, kPages * kPageSize) != desktop::SystemCallError::kSuccess;
    failures += desktop::base::handleClose(vmar) != desktop::SystemCallError::kSuccess;
    failures += desktop::base::handleClose(pages) != desktop::SystemCallError::kSuccess;

    counted = (moved + kPages == before) && (childCharge == kPages) && (returned == before);
    if (!counted) {
      debugf(
          "  attempt %d: this process paid for %llu page(s), then %llu with the charge moved and "
          "%llu once the other ended; the other paid for %llu.\n",
          attempt + 1, static_cast<unsigned long long>(before),
          static_cast<unsigned long long>(moved), static_cast<unsigned long long>(returned),
          static_cast<unsigned long long>(childCharge));
    }
  }

  if (!counted) {
    debugf("  no attempt saw the charge move and come back exactly.\n");
    ++failures;
  }

  // Memory nobody allocated is charged to nobody.
  desktop::PagesetHandle archive;
  if (desktop::base::pagesetBootArchive(&archive) == desktop::SystemCallError::kSuccess) {
    if (desktop::base::pagesetCharge(archive, desktop::kCurrentProcess) !=
        desktop::SystemCallError::kInvalid) {
      debugf("  the boot archive's charge moved.\n");
      ++failures;
    }
    desktop::base::handleClose(archive);
  } else {
    ++failures;
  }

  return failures;
}

// Offering volatile memory while the system does not need it.
//
// Volatile memory is memory a program keeps only because keeping it is cheaper than rebuilding it.
// Offering it counts its pages as available to the system; withdrawing the offer reports whether
// they are still there. Nothing requests them here, so they are.
//
// The cache count is the whole machine's, and also counts every page a pager has supplied: code any
// process, this one included, faults in while it is sampled moves it. So the offer is made up to
// three times, and one attempt that sees exactly the offered pages come and go is enough. A page
// faults in once, while an accounting mistake would show in every attempt.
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

  constexpr int kAttempts = 3;
  auto counted = false;
  for (int attempt = 0; (attempt < kAttempts) && !counted && !failures; ++attempt) {
    desktop::SystemMemoryInfo before = {};
    if (auto error = desktop::base::systemMemoryInfo(&before);
        error != desktop::SystemCallError::kSuccess) {
      debugf("  systemMemoryInfo failed with %ld.\n", static_cast<long>(error));
      return 1;
    }

    bool retained = false;
    failures += desktop::base::pagesetSetVolatile(offered, true, &retained) !=
                desktop::SystemCallError::kSuccess;
    failures += !retained;

    desktop::SystemMemoryInfo during = {};
    desktop::base::systemMemoryInfo(&during);

    // Withdrawn with nothing having needed it: the pages belong to the program again and still
    // hold what was written.
    failures += desktop::base::pagesetSetVolatile(offered, false, &retained) !=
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
    counted = (during.cachedPages == before.cachedPages + kCachePages) &&
              (after.cachedPages == before.cachedPages);
    if (!counted) {
      debugf("  attempt %d: the cache went from %llu to %llu with %zu page(s) offered, then to "
             "%llu.\n",
             attempt + 1, static_cast<unsigned long long>(before.cachedPages),
             static_cast<unsigned long long>(during.cachedPages), kCachePages,
             static_cast<unsigned long long>(after.cachedPages));
    }
  }

  if (!counted) {
    debugf("  no attempt counted the offered pages exactly.\n");
    ++failures;
  }

  failures += desktop::base::vmarFree(vmar, offeredAt, kCachePages * kPageSize) !=
              desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(vmar) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(offered) != desktop::SystemCallError::kSuccess;

  debugf("  %zu offered page(s) came back whole.\n", kCachePages);
  return failures;
}

// Offering volatile memory when the system does need it.
//
// The kernel is told to simulate having no memory left rather than actually being emptied. Every
// path under test reads one number (free pages, plus the cache for the pressure level), and
// systemSimulateShortage is subtracted from it, so the sweep compresses and reclaims and the level
// moves exactly as under a real shortage. See kernel/memory/memory.md.
//
// Real exhaustion would make allocations fail in every other process at the same time (DesktopFs,
// Volumes, the Compositor), on paths not all hardened for it, so a failure would as likely be a
// service crashing as a reclamation bug, and faulting in every page takes minutes.
//
// Not covered: that an allocation which genuinely cannot be satisfied reclaims a page.
// endsAProcessOverItsLimit covers that path with a bounded process rather than a bounded machine.
static int purgesVolatileUnderPressure() {
  constexpr size_t kPageSize = 0x1000;

  // How long to wait for the sweep, which runs every 250 ms. Only one tick is needed, but the sweep
  // runs at low priority and a busy emulated machine can delay it; the bound costs nothing when the
  // sweep is prompt, since the wait ends as soon as it has run.
  constexpr int kSweepAttempts = 600;
  constexpr long kSweepPause = 50 * 1000 * 1000;

  debugf("Telling the machine its memory is gone:\n");
  int failures = 0;

  desktop::SystemMemoryInfo before = {};
  if (auto error = desktop::base::systemMemoryInfo(&before);
      error != desktop::SystemCallError::kSuccess) {
    debugf("  systemMemoryInfo failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // At rest, after the machine has read many files.
  failures += before.pressure != desktop::MemoryPressure::kNormal;
  failures += !before.cachedPages;

  // Two caches of the same size, one offered to the system and one not; the difference between them
  // by the end is what volatile memory means.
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

  bool retained = false;
  failures += desktop::base::pagesetSetVolatile(offered, true, &retained) !=
              desktop::SystemCallError::kSuccess;
  failures += !retained;

  // Watching the level rather than polling it, bound before the shortage is simulated so the
  // binding catches the first change.
  constexpr uintptr_t kPressureKey = 0x9e55;
  desktop::PressureHandle pressure;
  desktop::PortHandle port;
  auto watching = desktop::base::systemPressureObject(&pressure);
  if (watching == desktop::SystemCallError::kSuccess) {
    watching = desktop::base::portCreate(&port);
  }
  if (watching == desktop::SystemCallError::kSuccess) {
    watching = desktop::base::objectWaitAsync(pressure, port, kPressureKey,
                                              desktop::kSignalPressure, desktop::kWaitEdge);
  }
  if (watching != desktop::SystemCallError::kSuccess) {
    debugf("  watching memory pressure failed with %ld.\n", static_cast<long>(watching));
    return 1;
  }

  // Everything the level counts as available, so the machine is below every threshold whatever they
  // are. A shortage landing exactly on one would test arithmetic this test should not depend on.
  //
  // It also makes the sweep skip compression, which it does below half its mark, as a real severe
  // shortage would. Compression has its own test in kernel/memory/compress_test.cpp.
  auto shortage = before.freePages + before.cachedPages;
  uint64_t restored = 0;
  if (auto told = desktop::base::systemSimulateShortage(shortage, &restored);
      told != desktop::SystemCallError::kSuccess) {
    debugf("  simulating a shortage of %llu page(s) failed with %ld.\n",
           static_cast<unsigned long long>(shortage), static_cast<long>(told));
    return failures + 1;
  }
  failures += restored != 0;

  // The level changes in the same call, so this is already true; read rather than waited for, since
  // a wait would pass either way.
  desktop::SystemMemoryInfo during = {};
  desktop::base::systemMemoryInfo(&during);
  auto highest = during.pressure;
  if (highest == desktop::MemoryPressure::kNormal) {
    debugf("  pretending %llu page(s) away left the level at normal.\n",
           static_cast<unsigned long long>(shortage));
    ++failures;
  }

  // The sweep takes the offer. Repeating the current volatility state reports retention without
  // withdrawing the offer.
  int sweeps = 0;
  for (; retained && (sweeps < kSweepAttempts); ++sweeps) {
    timespec pause = {0, kSweepPause};
    nanosleep(&pause, nullptr);
    failures += desktop::base::pagesetSetVolatile(offered, true, &retained) !=
                desktop::SystemCallError::kSuccess;
  }

  if (retained) {
    debugf("  a volatile cache survived %d sweep(s) of simulated pressure.\n", sweeps);
    ++failures;
  }

  // Restored regardless of what happened above; otherwise every later test would run against a
  // kernel that believes it is out of memory.
  uint64_t stillPretending = 0;
  failures += desktop::base::systemSimulateShortage(0, &stillPretending) !=
              desktop::SystemCallError::kSuccess;
  failures += stillPretending != shortage;

  // The recovery must also be reported, which the level's looser exit threshold governs.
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

  // Withdrawing the offer. Under the pressure above the system will have taken these pages, which
  // only retained reports; the memory itself would not show it.
  failures += desktop::base::pagesetSetVolatile(offered, false, &retained) !=
              desktop::SystemCallError::kSuccess;
  if (retained) {
    debugf("  a volatile cache survived memory pressure.\n");
    ++failures;
  }

  // A purged page reads as zeros rather than faulting. A purge can stop partway (the sweep reaches
  // its target, or this test withdrew the offer while a pass was under way), so a page may also
  // have kept its contents; nothing else is acceptable.
  auto offeredBytes = reinterpret_cast<const volatile char *>(offeredAt);
  size_t survivors = 0;
  for (size_t page = 0; page < kCachePages; ++page) {
    auto value = offeredBytes[page * kPageSize];
    survivors += value == kPattern;
    if ((value != 0) && (value != kPattern)) {
      debugf("  offered page %zu reads %d, neither its contents nor zeroes.\n", page,
             static_cast<int>(value));
      ++failures;
    }
  }

  // The page that was never offered is untouched.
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

  // The watcher was notified. The level changed at least twice (up and back down), and the packet
  // for the first change stays queued until taken, so one is waiting whatever happened after it.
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

// A persistent edge binding on the pressure levels gets one packet per change and none while the
// level stays put.
//
// Both changes are made by systemSimulateShortage, which reevaluates the level before returning, so
// each packet is already queued when the call returns and nothing here waits on the sweep to move
// the level. The timed waits span more than a sweep, which reevaluates without changing anything.
static int reportsEachPressureChangeOnce() {
  constexpr uintptr_t kPressureKey = 0x9e56;
  constexpr int64_t kLongerThanASweep = 400 * 1000;
  int failures = 0;

  desktop::PressureHandle pressure;
  desktop::PortHandle port;
  auto watching = desktop::base::systemPressureObject(&pressure);
  if (watching == desktop::SystemCallError::kSuccess) {
    watching = desktop::base::portCreate(&port);
  }
  if (watching == desktop::SystemCallError::kSuccess) {
    watching = desktop::base::objectWaitAsync(pressure, port, kPressureKey,
                                              desktop::kSignalPressure, desktop::kWaitEdge);
  }
  if (watching != desktop::SystemCallError::kSuccess) {
    debugf("  watching memory pressure failed with %ld.\n", static_cast<long>(watching));
    return 1;
  }

  // Counts the packets a wait of `timeout` finds, taking one at a time so each is a separate
  // dequeue and rearm, and keeps the level the last one observed.
  uint32_t observed = 0;
  auto packets = [&](int64_t timeout) {
    int found = 0;
    for (;;) {
      desktop::PortPacket packet{};
      size_t delivered = 1;
      auto told =
          desktop::base::portWait(port, &packet, &delivered, deadlineIn(found ? 0 : timeout));
      if (told != desktop::SystemCallError::kSuccess) {
        failures += told != desktop::SystemCallError::kTimedOut;
        return found;
      }

      failures += packet.key != kPressureKey;
      observed = packet.signal.observed & desktop::kSignalPressure;

      // A busy loop would never stop; this is far past any real count.
      if (++found > 16) {
        return found;
      }
    }
  };

  auto level = [] {
    desktop::SystemMemoryInfo info = {};
    desktop::base::systemMemoryInfo(&info);
    return info;
  };

  auto before = level();
  if (before.pressure != desktop::MemoryPressure::kNormal) {
    debugf("  pressure was %d before the test.\n", static_cast<int>(before.pressure));
    ++failures;
  }

  // Earlier tests have changed the level, which must not leave a new binding owed a packet.
  if (auto stale = packets(kLongerThanASweep)) {
    debugf("  %d packet(s) arrived while the level stayed put.\n", stale);
    ++failures;
  }

  // Everything the level counts as available, as in purgesVolatileUnderPressure.
  auto shortage = before.freePages + before.cachedPages;
  uint64_t restored = 0;
  if (desktop::base::systemSimulateShortage(shortage, &restored) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  simulating a shortage failed.\n");
    return failures + 1;
  }

  auto rose = packets(0);
  auto during = level();
  failures += during.pressure == desktop::MemoryPressure::kNormal;

  // The packet carries the level it reported, which is the one the call above left.
  auto levelSignal = [](desktop::MemoryPressure pressure) {
    switch (pressure) {
    case desktop::MemoryPressure::kWarning:
      return desktop::kSignalPressureWarning;
    case desktop::MemoryPressure::kCritical:
      return desktop::kSignalPressureCritical;
    default:
      return desktop::kSignalPressureNormal;
    }
  };
  if (observed != levelSignal(during.pressure)) {
    debugf("  the rising packet observed 0x%x for level %d.\n", observed,
           static_cast<int>(during.pressure));
    ++failures;
  }

  // Read after the packet, which is what a watcher does; a busy loop shows up here.
  auto rearmed = packets(0);

  uint64_t pretended = 0;
  failures +=
      desktop::base::systemSimulateShortage(0, &pretended) != desktop::SystemCallError::kSuccess;
  auto fell = packets(0);
  auto after = level();
  failures += after.pressure != desktop::MemoryPressure::kNormal;
  auto settled = packets(kLongerThanASweep);

  if ((rose != 1) || (rearmed != 0) || (fell != 1) || (settled != 0)) {
    debugf("  packets: %d on rising, %d after reading, %d on falling, %d once settled; expected 1, "
           "0, 1, 0.\n",
           rose, rearmed, fell, settled);
    ++failures;
  }

  failures += desktop::base::handleClose(port) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::handleClose(pressure) != desktop::SystemCallError::kSuccess;
  return failures;
}

// The anonymous-memory part of useProcessMemoryInfo below, attempted once. Returns the number of
// failed checks, and `complain` says whether to report them, since an attempt about to be retried
// has nothing to report.
//
// A separate function because it is retried, as is copyOnWriteCounts. These are process-wide
// counts, and this process gains and releases pages for reasons of its own (deferred work from an
// earlier released mapping, an allocator returning memory, a pager collecting a page). One of those
// landing between two samples moves every comparison against the first, and it can move them by
// more than the 64 pages measured, so a tolerance wide enough to absorb it would measure nothing.
// Discarding the attempt keeps the check exact.
static int anonymousCounts(size_t kPages, size_t kPageSize, bool complain) {
  constexpr int kAnonymous = MAP_PRIVATE | MAP_ANONYMOUS;
  int failures = 0;

  desktop::ProcessMemoryInfo before = {};
  if (desktop::base::processMemoryInfo(desktop::kCurrentProcess, &before) !=
      desktop::SystemCallError::kSuccess) {
    return 1;
  }

  auto region = mmap(nullptr, kPages * kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0);
  if (region == MAP_FAILED) {
    debugf("Mapping %zu pages failed with %d.\n", kPages, errno);
    return 1;
  }

  // Nothing yet. The mapping reserves addresses without producing pages until touched, which is
  // what makes this system overcommit.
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

  // Memory this process produced, so every page is its own.
  failures += touched.privatePages != before.privatePages + kPages;

  failures += munmap(region, kPages * kPageSize) != 0;

  // Exactly back. The page tables remain: they belong to the address space and are released only
  // with it, so later mappings near these addresses reuse them.
  desktop::ProcessMemoryInfo released = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &released);
  failures += released.residentPages != before.residentPages;
  failures += released.tablePages != touched.tablePages;
  failures += released.privatePages != before.privatePages;

  if (failures && complain) {
    desktop::base::logError("Resident pages ran %llu, %llu, %llu, %llu across %zu page(s).",
                            static_cast<unsigned long long>(before.residentPages),
                            static_cast<unsigned long long>(mapped.residentPages),
                            static_cast<unsigned long long>(touched.residentPages),
                            static_cast<unsigned long long>(released.residentPages), kPages);
  }
  return failures;
}

// The copy-on-write part of useProcessMemoryInfo below, attempted once and retried for the reason
// anonymousCounts gives. Returns the number of failed checks, and `complain` says whether to report
// them.
static int copyOnWriteCounts(size_t kPages, size_t kPageSize, bool complain) {
  int failures = 0;

  desktop::ProcessMemoryInfo baseline = {};
  if (desktop::base::processMemoryInfo(desktop::kCurrentProcess, &baseline) !=
      desktop::SystemCallError::kSuccess) {
    return 1;
  }

  // Copy-on-write, where a private copy replaces a page the mapping was only reading. Both are
  // resident in this address space, so the count must not change when one replaces the other.
  desktop::PagesetHandle pageset;
  desktop::VmarHandle vmar;
  uintptr_t reserved = 0;

  auto prepared = desktop::base::pagesetCreate(kPages * kPageSize, 0, &pageset);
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

  // Read-only, since vmarAlloc makes that copy-on-write; a writable window would be refused rather
  // than copied.
  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.size = kPages * kPageSize;
  request.protection = desktop::MemoryPermissions::kRead;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = pageset;

  uintptr_t window = 0;
  failures += desktop::base::vmarMap(&request, &window) != desktop::SystemCallError::kSuccess;
  failures += desktop::base::vmarAlloc(vmar, window, kPages * kPageSize,
                                       desktop::MemoryPermissions::kReadWrite,
                                       &window) != desktop::SystemCallError::kSuccess;

  // Reading shows the pageset's own pages, one resident page each.
  auto shown = reinterpret_cast<volatile char *>(window);
  for (size_t page = 0; page < kPages; ++page) {
    (void)shown[page * kPageSize];
  }

  desktop::ProcessMemoryInfo showing = {};
  desktop::base::processMemoryInfo(desktop::kCurrentProcess, &showing);
  failures += showing.residentPages != baseline.residentPages + kPages;

  // Resident here but not this process's own: they are the pageset's pages, and ending this process
  // would free none of them. This is why the two counts are separate.
  if (showing.privatePages != baseline.privatePages) {
    if (complain)
      desktop::base::logError("Showing %zu pageset page(s) moved private pages from %llu to %llu.",
                              kPages, static_cast<unsigned long long>(baseline.privatePages),
                              static_cast<unsigned long long>(showing.privatePages));
    ++failures;
  }

  // Writing makes the copy. One page replaces the other, so nothing changes.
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

  // Now they are this process's own: the copy is memory ending this process would free, while the
  // page it replaced was not.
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

// A process's memory use, counted as its page tables are built and removed.
//
// The count belongs to the address space rather than the process, so it follows the pages
// themselves: touching a page adds one, releasing the range removes it, and a copy-on-write page
// replacing a shared one changes nothing, since one page replaces another.
static int useProcessMemoryInfo() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 64;
  int failures = 0;

  desktop::ProcessMemoryInfo before = {};
  if (auto error = desktop::base::processMemoryInfo(desktop::kCurrentProcess, &before);
      error != desktop::SystemCallError::kSuccess) {
    debugf("processMemoryInfo failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  // A running process has memory and page tables, so neither can be zero. Some of its memory is its
  // own and some is the image, so the private count is neither zero nor all of it.
  failures += !before.residentPages;
  failures += !before.tablePages;
  failures += !before.privatePages;
  failures += before.privatePages > before.residentPages;

  // Each part is retried, and only a run where every attempt saw the counts move is a failure.
  constexpr unsigned kAttempts = 4;
  auto attempted = [&](int (*part)(size_t, size_t, bool)) {
    int result = 0;
    for (unsigned attempt = 0; attempt < kAttempts; ++attempt) {
      result = part(kPages, kPageSize, attempt + 1 == kAttempts);
      if (!result) {
        break;
      }
    }
    return result;
  };

  failures += attempted(anonymousCounts);
  failures += attempted(copyOnWriteCounts);

  // A handle must carry kObserve to be queried, and a bad out pointer is rejected before anything
  // is resolved through it.
  failures += desktop::base::processMemoryInfo(desktop::kCurrentProcess, nullptr) !=
              desktop::SystemCallError::kFault;

  return failures;
}

// This process's counters through both processList and processMemoryInfo, compared once. Returns
// how many of the three comparisons failed, and `complain` says whether to report them.
//
// Retried by the caller, like copyOnWriteCounts: the two calls read a moment apart, and more than
// this thread changes in between. A pager collecting pages of a pageset mapped here takes them
// whenever it runs, moving these counters far more than two nearby reads should need to allow for.
// The tolerance stays small and the attempt is discarded instead, since widening it would give up
// what is tested: that these are two views of one set of counters.
static int processListCounters(uint64_t id, bool complain) {
  constexpr size_t kBatch = desktop::kMaxProcessListBatch;

  desktop::ProcessListEntry self = {};
  auto found = false;
  uint64_t after = 0;

  for (;;) {
    desktop::ProcessListEntry entries[kBatch];
    size_t reported = kBatch;

    if (desktop::base::processList(after, entries, &reported) !=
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

// Reads every process in batches, and cross-checks what it reports about this one.
//
// The claim under test is that this and processMemoryInfo are two views of one set of counters, so
// the key assertions compare the two and check that the walk resumes where it said it would.
static int useProcessList() {
  constexpr size_t kBatch = desktop::kMaxProcessListBatch;
  int failures = 0;

  std::vector<desktop::ProcessListEntry> all;
  uint64_t after = 0;
  for (;;) {
    desktop::ProcessListEntry entries[kBatch];
    size_t reported = kBatch;

    if (auto error = desktop::base::processList(after, entries, &reported);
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

  // A machine running this test has a kernel, a Loader, a namespace and much else.
  failures += all.size() < 4;

  // Ascending, each identity once, which makes resuming from one well-defined.
  for (size_t index = 1; index < all.size(); ++index) {
    failures += all[index].id <= all[index - 1].id;
  }

  // The kernel is first, with identity zero, and is not on the live list, so its presence shows the
  // walk does not just report that list.
  failures += all.empty() || all.front().id || !all.front().system;

  uint64_t id = 0;
  uint64_t parentId = 0;
  processIds(id, parentId);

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

  // One at a time reaches the same set. A process may start or end meanwhile, so identities are
  // compared as a subset rather than for equality: the test is that the cursor advances without
  // repeating, not that the machine is static.
  std::vector<uint64_t> paged;
  after = 0;
  for (;;) {
    desktop::ProcessListEntry one = {};
    size_t reported = 1;

    if (desktop::base::processList(after, &one, &reported) != desktop::SystemCallError::kSuccess) {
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

  // Every process the batched walk found that is still running must also be found by the
  // single-entry walk.
  for (const auto &entry : all) {
    if (entry.state != desktop::ProcessListState::kRunning) {
      continue;
    }

    if (std::find(paged.begin(), paged.end(), entry.id) == paged.end()) {
      failures += (entry.id == id);
    }
  }

  // What the call rejects: a zero-sized batch is kInvalid, and a buffer or count the caller does
  // not own is kFault, checked before walking, so a rejected call writes nothing. A batch past the
  // limit is taken as the limit.
  desktop::ProcessListEntry scratch[desktop::kMaxProcessListBatch + 1];
  size_t reported = 0;
  failures +=
      desktop::base::processList(0, scratch, &reported) != desktop::SystemCallError::kInvalid;
  reported = desktop::kMaxProcessListBatch + 1;
  failures +=
      desktop::base::processList(0, scratch, &reported) != desktop::SystemCallError::kSuccess;
  failures += reported > desktop::kMaxProcessListBatch;
  reported = 1;
  failures += desktop::base::processList(0, nullptr, &reported) != desktop::SystemCallError::kFault;
  failures += desktop::base::processList(0, scratch, nullptr) != desktop::SystemCallError::kFault;

  // An identity past every process returns an empty result rather than failing, which is what a
  // caller resuming from the end of the list sees.
  reported = 1;
  failures += desktop::base::processList(all.back().id + 1000, scratch, &reported) !=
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

// A process's processor time, including the quantum in progress.
//
// The correction is the reason for this helper. Time is charged when a thread gives up a processor,
// so a program running unpreempted on an idle machine is charged nothing however long it runs, and
// the charged total alone would say so.
static uint64_t chargedMicroseconds(uint64_t id, uint64_t &uptime, int &failures) {
  constexpr size_t kBatch = desktop::kMaxProcessListBatch;
  uint64_t charged = 0;
  bool found = false;
  uint64_t after = 0;

  for (;;) {
    desktop::ProcessListEntry entries[kBatch];
    size_t reported = kBatch;

    if (auto error = desktop::base::processList(after, entries, &reported);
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
  size_t count = desktop::kMaxProcessorInfoCount;
  if (auto error = desktop::base::systemProcessorInfo(processors, &count, &uptime);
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

  // Every check below reports what it was when it fails. A dozen checks share one counter, so each
  // must identify itself for an intermittent failure to be diagnosable. See README.md on what a
  // failing suite should report.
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
  size_t count = desktop::kMaxProcessorInfoCount;

  if (auto error = desktop::base::systemProcessorInfo(processors, &count, &uptime);
      error != desktop::SystemCallError::kSuccess) {
    debugf("systemProcessorInfo failed with %d.\n", static_cast<int>(error));
    return 1;
  }

  check(count, "no processors were reported", count, 0);
  check(uptime, "the machine reported no uptime", uptime, 0);

  for (size_t index = 0; index < count; ++index) {
    check(processors[index].number == index, "a processor is numbered out of order",
          processors[index].number, index);

    // Nothing can have used more time than the machine has been up, and no quantum can have started
    // after the uptime was read. The uptime is read after the processors, and a later start is
    // clamped to it, so both hold exactly; see systemProcessorInfo.
    check(processors[index].idleMicroseconds <= uptime, "a processor idled longer than the uptime",
          processors[index].idleMicroseconds, uptime);
    check(processors[index].quantumStart <= uptime, "a quantum began after the uptime was read",
          processors[index].quantumStart, uptime);
  }

  // Time advances, and no counter goes backward.
  desktop::SystemProcessorInfo again[desktop::kMaxProcessorInfoCount];
  uint64_t later = 0;
  size_t againCount = desktop::kMaxProcessorInfoCount;
  desktop::base::systemProcessorInfo(again, &againCount, &later);

  check(later > uptime, "the uptime did not move between two calls", later, uptime);
  check(againCount == count, "the processor count changed between two calls", againCount, count);
  for (size_t index = 0; (index < count) && (index < againCount); ++index) {
    check(again[index].idleMicroseconds >= processors[index].idleMicroseconds,
          "a processor's idle time went backwards", again[index].idleMicroseconds,
          processors[index].idleMicroseconds);
  }

  uint64_t id = 0;
  uint64_t parentId = 0;
  processIds(id, parentId);

  // A compute-bound interval, measured both ways. This is the key assertion: with nothing else
  // runnable, this thread is never preempted and so never charged, and only the in-flight
  // correction makes the result nonzero.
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

  // Most of the wall time, since the loop wants a processor and nothing else here does. Half is a
  // wide margin for a machine busy with its own work.
  check(spent >= (wall / 2), "the spin was charged less than half its wall time", spent, wall);

  // And no more than the machine could provide, with one processor's worth of slack, since the
  // bracketing readings are taken slightly outside the loop.
  check(spent <= ((wall * count) + kSpin), "the spin was charged more than the machine had to give",
        spent, (wall * count) + kSpin);

  if (failures) {
    desktop::base::logError(
        "Process %llu was charged %llu of %llu microsecond(s) across %zu processor(s).",
        static_cast<unsigned long long>(id), static_cast<unsigned long long>(spent),
        static_cast<unsigned long long>(wall), count);
  }

  // What the call rejects, and a capacity past the limit taken as the limit.
  size_t reported = 0;
  check(desktop::base::systemProcessorInfo(processors, &reported, &uptime) ==
            desktop::SystemCallError::kInvalid,
        "asking about no processors was not refused", 0, 0);
  desktop::SystemProcessorInfo extra[desktop::kMaxProcessorInfoCount + 1];
  reported = desktop::kMaxProcessorInfoCount + 1;
  check((desktop::base::systemProcessorInfo(extra, &reported, &uptime) ==
         desktop::SystemCallError::kSuccess) &&
            (reported <= desktop::kMaxProcessorInfoCount),
        "asking about more processors than the limit was not clamped",
        desktop::kMaxProcessorInfoCount + 1, reported);
  reported = 1;
  check(desktop::base::systemProcessorInfo(nullptr, &reported, &uptime) ==
            desktop::SystemCallError::kFault,
        "a null entry buffer was not refused", 0, 0);
  check(desktop::base::systemProcessorInfo(processors, &reported, nullptr) ==
            desktop::SystemCallError::kFault,
        "a null uptime was not refused", 0, 0);

  return failures;
}

// The page allocator's accounting, which has an exact invariant.
//
// For each region, the free blocks of each order, weighted by the order's size, sum to exactly the
// region's free pages. This is the relation the kernel's own self test checks, verified from user
// mode in a production build.
static int useAllocatorInfo() {
  int failures = 0;

  desktop::SystemRegionInfo regions[desktop::kMaxRegionInfoCount];
  size_t count = desktop::kMaxRegionInfoCount;

  if (auto error = desktop::base::systemRegionInfo(regions, &count);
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

    // The invariant: a block of order N is 2^N pages, and every free page is in exactly one block.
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

  // Ascending and non-overlapping, which findRegion's arithmetic depends on.
  for (size_t index = 1; index < count; ++index) {
    failures += regions[index].base <= regions[index - 1].base;
    failures += regions[index - 1].base + (regions[index - 1].pages * 0x1000) > regions[index].base;
  }

  desktop::SystemMemoryInfo memory = {};
  desktop::base::systemMemoryInfo(&memory);

  // The regions are the page database, so their total is exactly the machine's total.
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

  // The free count and the sum over regions differ by exactly the pages parked in processor
  // magazines.
  //
  // They are read a moment apart on a running machine, so this is checked as a bound rather than
  // equality, but the bound shows the magazine figure means what it claims: without it the two
  // numbers would differ unaccountably.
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

  // What the calls reject, and a capacity past the limit taken as the limit.
  size_t reported = 0;
  failures +=
      desktop::base::systemRegionInfo(regions, &reported) != desktop::SystemCallError::kInvalid;
  desktop::SystemRegionInfo extra[desktop::kMaxRegionInfoCount + 1];
  reported = desktop::kMaxRegionInfoCount + 1;
  failures +=
      desktop::base::systemRegionInfo(extra, &reported) != desktop::SystemCallError::kSuccess;
  failures += reported > desktop::kMaxRegionInfoCount;
  reported = 1;
  failures +=
      desktop::base::systemRegionInfo(nullptr, &reported) != desktop::SystemCallError::kFault;
  failures += desktop::base::systemPoolInfo(nullptr) != desktop::SystemCallError::kFault;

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

  // mprotect is the C library path to the same protection operation. No access must refuse both
  // directions through a system call, and restoring the mapping must reveal the same bytes.
  failures += mprotect(writable, kPageSize, PROT_NONE) != 0;
  const char protectedOutput[] = "A write into protected mmap memory must fail.\n";
  size_t accessed = 0;
  auto refusedRead = desktop::base::debugWrite(writable, 1, &accessed);
  auto refusedProtectedWrite = desktop::base::debugWrite(
      protectedOutput, sizeof(protectedOutput) - 1, reinterpret_cast<size_t *>(writable));
  failures += refusedRead != desktop::SystemCallError::kFault;
  failures += refusedProtectedWrite != desktop::SystemCallError::kFault;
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
  failures += refusedWrite != desktop::SystemCallError::kFault;
  failures += munmap(readOnly, kPageSize) != 0;

  // Reserve three inaccessible pages and replace only the middle one. The two guard pages stay
  // reserved and inaccessible while MAP_FIXED creates a fresh read/write mapping between them.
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
  failures += firstGuard != desktop::SystemCallError::kFault;
  failures += lastGuard != desktop::SystemCallError::kFault;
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

  // Every combination MemoryPermissions cannot represent is rejected rather than silently granting
  // read access, including execute-only and unknown bits.
  constexpr int kInvalidProtections[] = {PROT_WRITE, PROT_EXEC, PROT_WRITE | PROT_EXEC, 8};
  for (auto protection : kInvalidProtections) {
    errno = 0;
    auto invalid = mmap(nullptr, kPageSize, protection, kAnonymous, -1, 0);
    failures += invalid != MAP_FAILED || errno != EINVAL;
    if (invalid != MAP_FAILED) {
      munmap(invalid, kPageSize);
    }
  }

  // A non-fixed hint is only a preference. This one is outside the process VMAR, so a successful
  // mapping must have used an address the kernel chose.
  auto hinted = mmap(reinterpret_cast<void *>(kPageSize), kPageSize, PROT_READ | PROT_EXEC,
                     kAnonymous, -1, 0);
  failures += hinted == MAP_FAILED || hinted == reinterpret_cast<void *>(kPageSize);
  if (hinted != MAP_FAILED) {
    failures += munmap(hinted, kPageSize) != 0;
  }

  debugf("Anonymous mmap protection and replacement checks: %s.\n", failures ? "failed" : "passed");
  return failures;
}

// Changing the protection of existing memory. A protection is both a live page-table property and a
// promise bounded by the mapping that created it: removing access must preserve the pages,
// restoring it must not exceed the original promise, and a range that cannot be changed in full
// must not be changed at all.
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
                                   desktop::MemoryPermissions::kReadWrite, &allocated);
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

  error =
      desktop::base::vmarProtect(vmar, allocated + kPageSize, 1, desktop::MemoryPermissions::kRead);
  if (!expect("Making one page read-only", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  const char output[] = "A kernel write after restoring protection.\n";
  error = desktop::base::debugWrite(output, sizeof(output) - 1, second);
  if (!expect("Writing through a read-only out parameter", error,
              desktop::SystemCallError::kFault) ||
      *second != 0x12345678) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated + kPageSize, kPageSize,
                                     desktop::MemoryPermissions::kReadWrite);
  if (!expect("Restoring write access", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::debugWrite(output, sizeof(output) - 1, second);
  if (!expect("Writing through the restored out parameter", error,
              desktop::SystemCallError::kSuccess) ||
      *second != sizeof(output) - 1) {
    return 1;
  }

  error =
      desktop::base::vmarProtect(vmar, allocated, kPageSize, desktop::MemoryPermissions::kNoAccess);
  if (!expect("Removing all access", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  size_t written = 0;
  error = desktop::base::debugWrite(first, strlen("Protection keeps this string.\n"), &written);
  if (!expect("Reading no-access memory", error, desktop::SystemCallError::kFault)) {
    return 1;
  }

  error =
      desktop::base::debugWrite(output, sizeof(output) - 1, reinterpret_cast<size_t *>(allocated));
  if (!expect("Writing no-access memory", error, desktop::SystemCallError::kFault)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated, kPageSize, desktop::MemoryPermissions::kRead);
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
                                     desktop::MemoryPermissions::kNoAccess);
  if (!expect("Protecting adjacent mapping spans", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated, 2 * kPageSize,
                                     desktop::MemoryPermissions::kReadWrite);
  if (!expect("Restoring adjacent mapping spans", error, desktop::SystemCallError::kSuccess) ||
      strcmp(first, "Protection keeps this string.\n") != 0) {
    return 1;
  }

  // A page with no PTE stays demand-paged while inaccessible. Restoring it must produce the same
  // fresh zero page its first access would have.
  error = desktop::base::vmarProtect(vmar, allocated + 2 * kPageSize, kPageSize,
                                     desktop::MemoryPermissions::kNoAccess);
  if (!expect("Protecting an untouched page", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated + 2 * kPageSize, kPageSize,
                                     desktop::MemoryPermissions::kReadWrite);
  if (!expect("Restoring an untouched page", error, desktop::SystemCallError::kSuccess) || *third) {
    return 1;
  }

  // The fifth page is a hole. The fourth is mapped, and must remain writable when a request
  // covering both is rejected.
  error = desktop::base::vmarProtect(vmar, allocated + 3 * kPageSize, 2 * kPageSize,
                                     desktop::MemoryPermissions::kRead);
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
  error = desktop::base::pagesetCreate(kPageSize, 0, &pageset);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::pagesetAlloc(pageset, 0, kPageSize);
  }

  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.requestedStart = allocated + 5 * kPageSize;
  request.size = kPageSize;
  request.protection = desktop::MemoryPermissions::kRead;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = pageset;

  uintptr_t readOnly = 0;
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::vmarMap(&request, &readOnly);
  }

  if (!expect("Mapping memory with a read-only ceiling", error,
              desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error =
      desktop::base::vmarProtect(vmar, readOnly, kPageSize, desktop::MemoryPermissions::kReadWrite);
  if (!expect("Exceeding the original mapping protection", error,
              desktop::SystemCallError::kAccessDenied)) {
    return 1;
  }

  error =
      desktop::base::vmarProtect(vmar, readOnly, kPageSize, desktop::MemoryPermissions::kNoAccess);
  if (!expect("Removing access from a read-only mapping", error,
              desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, readOnly, kPageSize, desktop::MemoryPermissions::kRead);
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
                                     desktop::MemoryPermissions::kReadWrite);
  if (!expect("Exceeding the VMAR handle rights", error, desktop::SystemCallError::kAccessDenied)) {
    return 1;
  }

  error =
      desktop::base::vmarProtect(reader, allocated, kPageSize, desktop::MemoryPermissions::kRead);
  if (!expect("Protecting through a read-only VMAR handle", error,
              desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  error = desktop::base::vmarProtect(vmar, allocated, kPageSize,
                                     desktop::MemoryPermissions::kReadWrite);
  if (!expect("Restoring through the full-rights VMAR handle", error,
              desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  if (!expect("Protecting zero bytes",
              desktop::base::vmarProtect(vmar, allocated, 0, desktop::MemoryPermissions::kRead),
              desktop::SystemCallError::kInvalid) ||
      !expect("Protecting from an unaligned address",
              desktop::base::vmarProtect(vmar, allocated + 1, kPageSize,
                                         desktop::MemoryPermissions::kRead),
              desktop::SystemCallError::kInvalid) ||
      !expect("Protecting outside the VMAR",
              desktop::base::vmarProtect(vmar, reserved + kReservationSize, kPageSize,
                                         desktop::MemoryPermissions::kRead),
              desktop::SystemCallError::kOutOfBounds) ||
      !expect("Using an invalid protection",
              desktop::base::vmarProtect(vmar, allocated, kPageSize,
                                         static_cast<desktop::MemoryPermissions>(-1)),
              desktop::SystemCallError::kInvalid) ||
      !expect("Using a VMAR handle named nothing",
              desktop::base::vmarProtect(desktop::VmarHandle(0), allocated, kPageSize,
                                         desktop::MemoryPermissions::kRead),
              desktop::SystemCallError::kBadFile)) {
    return 1;
  }

  // Leave one resident page protected while closing the VMAR, exercising the path that frees an
  // inaccessible page without making it present again.
  error = desktop::base::vmarProtect(vmar, allocated + 2 * kPageSize, kPageSize,
                                     desktop::MemoryPermissions::kNoAccess);
  if (!expect("Leaving a resident page inaccessible", error, desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  debugf("Closing protected memory: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(reader)),
         static_cast<long>(desktop::base::handleClose(pageset)),
         static_cast<long>(desktop::base::handleClose(vmar)));
  return 0;
}

// Mapping a pageset: memory that is not one process's private pages at one address.
//
// Three properties matter, none visible in a call's result. The same pageset mapped twice is the
// same memory, so a write through one mapping is readable through the other. Releasing a mapping
// removes the mapping but not the memory, so the pages remain visible through other mappings. And a
// pageset outlives its creating handle while anything maps it, so closing that handle midway
// changes nothing afterward.
static int mapPageset() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 4;
  constexpr size_t kExtent = kPages * kPageSize;

  desktop::PagesetHandle pageset;
  auto error = desktop::base::pagesetCreate(kExtent, 0, &pageset);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::pagesetAlloc(pageset, 0, kExtent);
  }

  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Preparing a pageset to map failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // A reservation in this process, large enough for several mappings of the pageset at once.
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
  request.protection = desktop::MemoryPermissions::kReadWrite;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = pageset;

  uintptr_t first = 0;
  error = desktop::base::vmarMap(&request, &first);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("vmarMap failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Nothing is behind these addresses yet. The read runs the demand path through a pageset rather
  // than the reservation, and must see zeros, as anonymous memory does.
  auto memory = reinterpret_cast<char *>(first);
  debugf("Mapped the pageset at %p, which reads as %u before anything writes to it.\n",
         reinterpret_cast<void *>(first), static_cast<unsigned char>(memory[0]));

  strcpy(memory, "Written through the first mapping.");

  // The same pageset mapped again elsewhere in the reservation, at an address the kernel chooses.
  // It is not a copy: both mappings show the pageset's pages.
  uintptr_t second = 0;
  error = desktop::base::vmarMap(&request, &second);
  debugf("Mapped it again at %p: %ld, and it says \"%s\".\n", reinterpret_cast<void *>(second),
         static_cast<long>(error), reinterpret_cast<char *>(second));

  // A window onto part of it: only the last two pages. Writing two pages into the first mapping and
  // reading the window's first byte checks the offset arithmetic.
  strcpy(memory + 2 * kPageSize, "Written two pages in.");

  auto window = request;
  window.pagesetOffset = 2 * kPageSize;
  window.size = 2 * kPageSize;

  uintptr_t third = 0;
  error = desktop::base::vmarMap(&window, &third);
  debugf("A window onto its last two pages at %p: %ld, which begins \"%s\".\n",
         reinterpret_cast<void *>(third), static_cast<long>(error),
         reinterpret_cast<char *>(third));

  // An unaligned offset, and a cache attribute contradicting the one the kernel already uses for
  // these pages, are kInvalid (22). A window extending past the end of the pageset is kOutOfBounds
  // (34). A reservation handle passed as a pageset is kBadFile (9).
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
  rejected.protection = desktop::MemoryPermissions::kNoAccess;
  uintptr_t inaccessible = 0;
  error = desktop::base::vmarMap(&rejected, &inaccessible);
  size_t inaccessibleRead = 0;
  auto refusedRead =
      desktop::base::debugWrite(reinterpret_cast<void *>(inaccessible), 1, &inaccessibleRead);
  auto refusedRaise =
      desktop::base::vmarProtect(vmar, inaccessible, kExtent, desktop::MemoryPermissions::kRead);
  debugf("Mapping protection nothing may touch: %ld, then reading and raising it: %ld, %ld.\n",
         static_cast<long>(error), static_cast<long>(refusedRead), static_cast<long>(refusedRaise));
  if ((error != desktop::SystemCallError::kSuccess) ||
      (refusedRead != desktop::SystemCallError::kFault) ||
      (refusedRaise != desktop::SystemCallError::kAccessDenied)) {
    return 1;
  }

  // Ordinary memory is in the kernel's direct map as write-back, and a second view with another
  // cache type could disagree with it. The attribute is for memory that is not RAM, which this
  // pageset is not.
  rejected = request;
  rejected.cache = desktop::MemoryCache::kUncacheable;
  auto refusedCache = desktop::base::vmarMap(&rejected, &nowhere);
  debugf("An uncacheable mapping of ordinary memory: %ld.\n", static_cast<long>(refusedCache));
  if (refusedCache != desktop::SystemCallError::kInvalid) {
    return 1;
  }

  // Claiming a device's interrupt line requires authority a program must be granted. The test suite
  // has no System handle, so it has nothing to present.
  desktop::InterruptHandle line;
  auto refusedInterrupt = desktop::base::interruptCreate(desktop::SystemHandle(), 0, 0, &line);
  debugf("Taking an interrupt line: %ld.\n", static_cast<long>(refusedInterrupt));
  if (refusedInterrupt != desktop::SystemCallError::kBadFile) {
    return 1;
  }

  // I/O ports follow the same rule in a different space: access requires a System handle with the
  // right, and an ordinary program has none. Whether a handle with the right works is tested by the
  // test service; see testServiceCaller.
  auto refusedPorts = desktop::base::ioPortsGrant(desktop::SystemHandle(), 0x3f8, 8);
  debugf("Taking a range of I/O ports: %ld.\n", static_cast<long>(refusedPorts));
  if (refusedPorts != desktop::SystemCallError::kBadFile) {
    return 1;
  }

  // Any program may read the kernel's generator; only a driver may credit it. Two identical reads
  // would mean the key never changed. See kernel/random.md.
  uint8_t randomBytes[2][32] = {};
  desktop::base::logInfo("Reading random bytes with a five-second seed timeout.");
  auto firstRandom =
      desktop::base::randomRead(randomBytes[0], sizeof(randomBytes[0]), deadlineIn(5000000));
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
      (unwritableRandom != desktop::SystemCallError::kFault) ||
      (refusedSeed != desktop::SystemCallError::kBadFile)) {
    return 1;
  }

  // Stopping the machine requires authority, like crediting the generator, and this program has
  // none: with no System handle the call cannot even reach the rights check. Running it here is
  // safe because it is refused; see services/power.md for what may request it.
  auto refusedPower =
      desktop::base::systemPower(desktop::SystemHandle(), desktop::SystemPowerAction::kOff);
  debugf("Asking the machine to stop: %ld.\n", static_cast<long>(refusedPower));
  if (refusedPower != desktop::SystemCallError::kBadFile) {
    return 1;
  }

  // Contiguous allocation is the one call that reveals physical addresses, half of what directing a
  // device at a buffer requires. An ordinary program has no System handle and cannot request it.
  desktop::PagesetHandle contiguous;
  uintptr_t physical = 0;
  auto system = desktop::base::systemHandle();
  auto refusedContiguous =
      desktop::base::pagesetCreateContiguous(system, 4 * kPageSize, 0, 0, &contiguous, &physical);
  debugf("Asking for contiguous memory: %ld.\n", static_cast<long>(refusedContiguous));
  if (system.isValid() || (refusedContiguous != desktop::SystemCallError::kBadFile)) {
    return 1;
  }

  uintptr_t scatteredAddresses[4] = {};
  desktop::PagesetHandle scattered;
  auto refusedScatter = desktop::base::pagesetCreateScatter(
      system, sizeof(scatteredAddresses) / sizeof(scatteredAddresses[0]) * kPageSize, 0, 0,
      &scattered, scatteredAddresses);
  debugf("Asking for scattered device memory: %ld.\n", static_cast<long>(refusedScatter));
  if (refusedScatter != desktop::SystemCallError::kBadFile) {
    return 1;
  }

  rejected = request;
  rejected.pageset = desktop::PagesetHandle(static_cast<uint64_t>(vmar));
  debugf("A pageset handle that names the reservation: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&rejected, &nowhere)));

  // Closing the pageset's creating handle while three mappings still show it. The mappings keep it
  // alive, so everything below still works, including producing a never-touched page, which only
  // the pageset can do.
  debugf("Closing the pageset handle while it is mapped: %ld.\n",
         static_cast<long>(desktop::base::handleClose(pageset)));

  debugf("The first mapping still says \"%s\", and its untouched last page reads as %u.\n", memory,
         static_cast<unsigned char>(memory[3 * kPageSize]));

  // Releasing one mapping removes the addresses and entries but leaves the pages, which belong to
  // the pageset and are still shown elsewhere. Anonymous memory would be gone here.
  debugf("Releasing the first mapping: %ld, and the second still says \"%s\".\n",
         static_cast<long>(desktop::base::vmarFree(vmar, first, kExtent)),
         reinterpret_cast<char *>(second));

  // Now nothing refers to the pageset: the reservation goes, with both remaining mappings, and the
  // pages are freed by the pageset itself rather than by either mapping.
  debugf("Closing the reservation: %ld.\n", static_cast<long>(desktop::base::handleClose(vmar)));

  // That last property is the one no result can show, so it is worth some boot time. Each iteration
  // maps two megabytes, touches every page so each is really allocated, then drops the reservation
  // and pageset together. The iterations are few enough not to slow the boot, so this does not
  // prove the property: a page outliving its pageset leaks two megabytes per iteration, and the
  // failure appears in whichever later part of the boot runs out of memory.
  constexpr size_t kTurnPages = 512;
  constexpr int kTurns = 64;
  for (int turn = 0; turn < kTurns; ++turn) {
    desktop::PagesetHandle each;
    desktop::VmarHandle region;
    uintptr_t start = 0;

    error = desktop::base::pagesetCreate(kTurnPages * kPageSize, 0, &each);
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

    // A write rather than a read, so nothing can satisfy it with a page shared by all unwritten
    // memory. There is no such page, and this would detect one.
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

// Converting a read-only pageset mapping into local memory, as vmarAlloc over one does.
//
// What no call reports: that the copy is a real copy, and that it is made no earlier than needed.
// Writing through it must work where writing through the mapping did not, the pageset's own page
// must be unchanged afterward, and a write to the pageset in between must be visible through a page
// not yet written and stop being visible once the write that copies it happens. All of this is only
// visible through a second mapping of the same pages.
static int copyPageset() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 4;
  constexpr size_t kExtent = kPages * kPageSize;

  // Three of four pages allocated. The fourth is within the mapping but absent from the pageset, so
  // there is nothing to copy.
  desktop::PagesetHandle pageset;
  desktop::VmarHandle vmar;
  uintptr_t reserved = 0;

  auto error = desktop::base::pagesetCreate(kExtent, 0, &pageset);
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
  request.protection = desktop::MemoryPermissions::kReadWrite;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = pageset;

  // The writable mapping, where the content is written and checked again after the copy.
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
  readOnly.protection = desktop::MemoryPermissions::kRead;

  uintptr_t view = 0;
  error = desktop::base::vmarMap(&readOnly, &view);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Mapping it read-only failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Read before the conversion, leaving the first page's entry in place and the other three without
  // one, so what follows must handle both.
  auto copy = reinterpret_cast<char *>(view);
  debugf("A read-only mapping at %p begins \"%s\".\n", reinterpret_cast<void *>(view), copy);

  uintptr_t taken = 0;
  error =
      desktop::base::vmarAlloc(vmar, view, kExtent, desktop::MemoryPermissions::kReadWrite, &taken);
  debugf("Allocating over the whole of it: %ld, at %p.\n", static_cast<long>(error),
         reinterpret_cast<void *>(taken));
  if (error != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  // The pageset's contents page by page, then the page it never allocated, which reads as the fresh
  // zero page an unbacked address gives.
  debugf("It says \"%s\", then \"%s\", then \"%s\", and its fourth page reads as %u.\n", copy,
         copy + kPageSize, copy + 2 * kPageSize, static_cast<unsigned char>(copy[3 * kPageSize]));

  // Nothing has been copied yet, which makes this copy-on-write rather than an immediate copy: the
  // second page is still the pageset's, so a write through the pageset shows through it.
  strcpy(source + kPageSize, "Written to the pageset after the copy was asked for.");
  debugf("Before it is written to, the second page says \"%s\".\n", copy + kPageSize);

  // The write that makes the copy, after which the two diverge.
  strcpy(copy + kPageSize, "Written through the copy's second page.");
  strcpy(source + kPageSize, "Written to the pageset once more.");
  debugf("After it is written to, it says \"%s\" while the pageset says \"%s\".\n",
         copy + kPageSize, source + kPageSize);

  // A write by the kernel rather than this process, into the third page, which is not yet written.
  // It goes through the direct map, where the read-only entry has no effect, so the copy must be
  // made before the out parameter is stored; otherwise the kernel would write the pageset's page
  // and every other mapping would see it.
  auto into = reinterpret_cast<uintptr_t *>(copy + 2 * kPageSize);
  error =
      desktop::base::vmarAlloc(vmar, 0, kPageSize, desktop::MemoryPermissions::kReadWrite, into);
  debugf("An out parameter written into an uncopied page: %ld, and the pageset's third page still "
         "says \"%s\".\n",
         static_cast<long>(error), source + 2 * kPageSize);

  // The write the read-only mapping refused, and the key check: the pageset's own page was not
  // written.
  strcpy(copy, "Written through the copy.");
  strcpy(copy + 3 * kPageSize, "Written to the page the pageset never had.");
  debugf("Written through it: \"%s\", while the pageset still says \"%s\".\n", copy, source);

  // Every kind of copy-on-write entry is now present: shared, copied by user mode, copied for a
  // kernel write, and private anonymous. Removing access must keep all four, and restoring it must
  // preserve which pages belong to this mapping rather than the pageset.
  error = desktop::base::vmarProtect(vmar, view, kExtent, desktop::MemoryPermissions::kNoAccess);
  size_t protectedWrite = 0;
  auto refused = desktop::base::debugWrite(copy, 1, &protectedWrite);
  auto restored =
      desktop::base::vmarProtect(vmar, view, kExtent, desktop::MemoryPermissions::kReadWrite);
  if (error != desktop::SystemCallError::kSuccess || refused != desktop::SystemCallError::kFault ||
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

  // The same addresses again, now ordinary local memory: nothing is left to copy, and existing
  // pages stay where they are.
  uintptr_t again = 0;
  debugf("Allocating over it a second time: %ld, and it still says \"%s\".\n",
         static_cast<long>(desktop::base::vmarAlloc(
             vmar, view, kExtent, desktop::MemoryPermissions::kReadWrite, &again)),
         copy);

  // A writable mapping is refused, since a copy of it would stop reflecting writes other mappings
  // of those pages can still make. kInvalid (22).
  uintptr_t refusedAddress = 0;
  debugf("Allocating over the writable mapping: %ld.\n",
         static_cast<long>(desktop::base::vmarAlloc(
             vmar, shared, kExtent, desktop::MemoryPermissions::kReadWrite, &refusedAddress)));

  // A range starting in empty space and ending inside a read-only mapping, showing the two are one
  // operation: zeros where there was nothing, the pageset's page where the mapping was.
  auto edge = readOnly;
  edge.requestedStart = reserved + 32 * kPageSize;
  edge.size = 2 * kPageSize;

  uintptr_t mapped = 0;
  error = desktop::base::vmarMap(&edge, &mapped);
  if (error == desktop::SystemCallError::kSuccess) {
    uintptr_t straddling = 0;
    error = desktop::base::vmarAlloc(vmar, mapped - 2 * kPageSize, 4 * kPageSize,
                                     desktop::MemoryPermissions::kReadWrite, &straddling);

    auto across = reinterpret_cast<char *>(mapped - 2 * kPageSize);
    debugf("Allocating across the edge of a read-only mapping: %ld. It reads as %u, then \"%s\".\n",
           static_cast<long>(error), static_cast<unsigned char>(across[0]), across + 2 * kPageSize);
  }

  debugf("Closing the copy's reservation and pageset: %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(vmar)),
         static_cast<long>(desktop::base::handleClose(pageset)));

  return 0;
}

// Exercises pagesets without mapping them: that a pageset is created, that a size is rounded up
// rather than rejected, that unacceptable sizes and ranges are rejected, and that closing the
// handle destroys it. Mapping is exercised by the tests above.
//
// Allocation is shown by what it does not do: the loop at the end allocates every page of half a
// terabyte of pagesets on a machine with half a gigabyte of memory, which only works because an
// allocated page is a promise rather than a page.
static int usePagesets() {
  constexpr size_t kPageSize = 0x1000;

  // The largest pageset the kernel creates. The limit is on the table describing the pages, not on
  // memory, since none of the pages exist yet.
  constexpr size_t kMaxSize = 0x40000000;

  desktop::PagesetHandle pageset;
  auto error = desktop::base::pagesetCreate(4 * kPageSize, 0, &pageset);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created a pageset of %llu pages: handle %llu.\n", 4ull,
         static_cast<unsigned long long>(static_cast<uint64_t>(pageset)));

  // The kernel rounds sizes up rather than rejecting them, so one byte becomes a page.
  desktop::PagesetHandle rounded;
  debugf("Creating one of a single byte: %ld.\n",
         static_cast<long>(desktop::base::pagesetCreate(1, 0, &rounded)));

  // A zero size, one that overflows when rounded to a page count, and one past the maximum are all
  // kInvalid (EINVAL, 22). The overflow case matters: a wrapped rounding would create a tiny
  // pageset for an enormous request instead of failing.
  desktop::PagesetHandle rejected;
  debugf("Zero: %ld. Overflowing the rounding: %ld. Past the limit: %ld.\n",
         static_cast<long>(desktop::base::pagesetCreate(0, 0, &rejected)),
         static_cast<long>(desktop::base::pagesetCreate(SIZE_MAX, 0, &rejected)),
         static_cast<long>(desktop::base::pagesetCreate(kMaxSize + kPageSize, 0, &rejected)));

  // Nowhere to store the handle, which is rejected before anything is created. kFault is EFAULT
  // (14).
  debugf("With nowhere to put the handle: %ld.\n",
         static_cast<long>(desktop::base::pagesetCreate(kPageSize, 0, nullptr)));

  // Allocating pages within it: the whole pageset, then one page in the middle. An
  // already-allocated page is left as is, so the second call succeeds at no cost. Neither produces
  // memory (that waits for a mapped page to be touched), so these results only say the range was
  // acceptable.
  debugf("Allocating all four pages: %ld. One in the middle again: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 0, 4 * kPageSize)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, kPageSize, 1)));

  // An unaligned offset and a zero size are kInvalid (22). An offset past the end, and a range
  // starting inside the pageset and extending past it, are kOutOfBounds (ERANGE, 34). The last
  // matters: a range is rejected whole rather than clipped.
  debugf("Unaligned offset: %ld. Zero size: %ld. Past the end: %ld. Running off the end: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 1, kPageSize)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 0, 0)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 4 * kPageSize, kPageSize)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 3 * kPageSize, 2 * kPageSize)));

  // A size the kernel rounds up, in the single-page pageset: one byte allocates the page.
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

  // The handle was the only reference, so it and everything allocated in its pageset are gone.
  debugf("Closing one again: %ld. Allocating in it: %ld.\n",
         static_cast<long>(desktop::base::handleClose(pageset)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 0, kPageSize)));

  // Creates the largest pageset, allocates every page and closes it, several times. One iteration
  // allocates a gigabyte on a machine with half of one, so an allocation that produced pages would
  // fail on the first; that half needs no repetition.
  //
  // The other half is the table describing the pages, two megabytes per iteration and the loop's
  // whole cost, so enough iterations for a leaked table to exhaust the machine would add seconds to
  // every boot. These few catch a table freed only on a path the later iterations take.
  constexpr int kTurns = 32;
  for (int i = 0; i < kTurns; ++i) {
    desktop::PagesetHandle each;
    error = desktop::base::pagesetCreate(kMaxSize, 0, &each);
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

  // A page of `target` the pager has not supplied. If given, this thread checks that it is rejected
  // as a system call buffer while it holds the request, the one case that would wait for itself.
  const void *refused = nullptr;

  int failures = 0;
};

void *answerPageRequest(void *context) {
  auto &answer = *static_cast<PagerAnswer *>(context);
  desktop::PortPacket packet{};
  size_t count = 1;
  auto error = desktop::base::portWait(answer.port, &packet, &count, desktop::kDeadlineNever);
  if ((error != desktop::SystemCallError::kSuccess) || (count != 1) ||
      (packet.type != desktop::PortPacket::Type::kPager) ||
      (packet.pager.command != desktop::PagerCommand::kRead) ||
      (packet.pager.offset != answer.expectedOffset) ||
      (packet.pager.length != answer.expectedLength)) {
    ++answer.failures;
    desktop::base::pagerFailPages(answer.pager, answer.target, answer.expectedOffset,
                                  answer.expectedLength, desktop::SystemCallError::kUnexpected);
    return nullptr;
  }

  // This thread is expected to answer, so it must not wait for the answer.
  if (answer.refused) {
    auto refused = desktop::base::portSend(
        answer.port, static_cast<const desktop::PortPacket *>(answer.refused));
    if (refused != desktop::SystemCallError::kFault) {
      ++answer.failures;
    }
  }

  error = desktop::base::pagerSupplyPages(answer.pager, answer.target, answer.expectedOffset,
                                          answer.source, answer.sourceOffset, answer.size);
  if (error != desktop::SystemCallError::kSuccess) {
    ++answer.failures;
    desktop::base::pagerFailPages(answer.pager, answer.target, answer.expectedOffset,
                                  answer.expectedLength, desktop::SystemCallError::kUnexpected);
  }
  return nullptr;
}

// The request a first write sends, and the reply that allows it.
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

  // A timeout rather than an indefinite wait, since the check is that a packet arrives at all: a
  // page wrongly left writable produces no fault and no request, and the responder would wait
  // forever instead of reporting it.
  auto error = desktop::base::portWait(answer.port, &packet, &count, deadlineIn(10000000));
  if ((error != desktop::SystemCallError::kSuccess) || (count != 1) ||
      (packet.type != desktop::PortPacket::Type::kPager) ||
      (packet.pager.command != desktop::PagerCommand::kWrite)) {
    ++answer.failures;
    return nullptr;
  }

  // A run of the wrong length is counted and then granted anyway. Answering only what was expected
  // would leave the writer waiting forever, a hang rather than a report.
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

// Exercises the user-space pager as a backing object rather than a virtual-address handler. The
// same pageset is mapped at several addresses, one request supplies the backing page for all of
// them, and a private mapping copies only after the pager has supplied the source.
static int usePager() {
  constexpr uintptr_t kKey = 0x7465737450616765;
  int failures = 0;

  auto port = desktop::base::Port::create();
  auto pager = desktop::base::Pager::create(port);

  // Four pages, fewer than one fault requests, so the first touch of any claims all of them and one
  // request answers for all four.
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

  // Two threads on one page, so both wait on the same request.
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

  // The run the fault claimed, all supplied by that one request and mapped by the fault that
  // resolved it. Reading them costs no further packet, as the check below confirms.
  failures += *reinterpret_cast<const unsigned char *>(first + kPagerPageSize) != 0x42;
  failures += *reinterpret_cast<const unsigned char *>(first + 2 * kPagerPageSize) != 0x53;
  failures += *reinterpret_cast<const unsigned char *>(first + 3 * kPagerPageSize) != 0x64;

  // The source has lost them. Supplying moves frames rather than copying, so those offsets now hold
  // zero pages the source produces on next access, which a program filling a buffer and handing it
  // over must know.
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
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kTimedOut;

  // A supplied page may be passed to a system call as a buffer. What it sends is whatever the pager
  // put there, so it is taken off the port again to leave nothing behind.
  failures += desktop::base::portSend(port, reinterpret_cast<const desktop::PortPacket *>(first)) !=
              desktop::SystemCallError::kSuccess;
  noneCount = 1;
  failures +=
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kSuccess;

  // An unsupplied page is waited for rather than rejected, which lets a program map a file and pass
  // part of it to a system call. It uses its own pageset, since everything in the one above has
  // arrived.
  auto blocked = pager.createPageset(kKey + 1, kPagerPageSize);
  auto blockedVmar = desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, kPagerPageSize);
  auto blockedAt = blockedVmar.map(blocked, kPagerPageSize, desktop::MemoryPermissions::kRead);

  // Filled again, since the supply above took what was there.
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

  // Supplying empties the source, so it takes a handle that may change the source. A holder that
  // may only read it is refused and the source keeps its page, as is a source another pager
  // backs, whose pages are that pager's cache.
  sourceBytes[0] = 0x31;
  auto readOnly = source.duplicate(desktop::PagesetRights::kRead);
  auto refused = pager.createPageset(kKey + 5, kPagerPageSize);
  auto readOnlySupply =
      desktop::base::pagerSupplyPages(pager, refused, 0, readOnly, 0, kPagerPageSize);
  debugf("Supplying from a read-only source handle: %ld.\n", static_cast<long>(readOnlySupply));
  failures += readOnlySupply != desktop::SystemCallError::kAccessDenied;
  failures += sourceBytes[0] != 0x31;
  failures += desktop::base::pagerSupplyPages(pager, refused, 0, target, 0, kPagerPageSize) !=
              desktop::SystemCallError::kInvalid;
  failures += *reinterpret_cast<const unsigned char *>(first) != 0x31;

  // Converting a mapping to private memory before touching it. Its first write must request the
  // source page, copy it, then retry the write without changing the adjacent shared page. It uses
  // its own pageset, so the write is what requests the page.
  auto copied = pager.createPageset(kKey + 2, 2 * kPagerPageSize);
  auto copiedVmar =
      desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, 4 * kPagerPageSize);
  auto sharedAt = copiedVmar.map(copied, 2 * kPagerPageSize, desktop::MemoryPermissions::kRead);
  auto privateAt = copiedVmar.map(copied, kPagerPageSize, desktop::MemoryPermissions::kRead,
                                  desktop::MemoryCache::kWriteBack, kPagerPageSize);
  copiedVmar.alloc(kPagerPageSize, desktop::MemoryPermissions::kReadWrite, privateAt);

  sourceBytes[kPagerPageSize] = 0x42;

  // The private mapping shows the pageset's second page, so that offset is what its first write
  // requests, and the run stops there, since the page before it was not reached by this fault.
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

  // The private page made its copy and the pageset's page is unchanged, as the second mapping of
  // the same offset shows.
  failures += *reinterpret_cast<const unsigned char *>(privateAt) != 0x5a;
  failures += *reinterpret_cast<const unsigned char *>(sharedAt + kPagerPageSize) != 0x42;

  noneCount = 1;
  failures +=
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kTimedOut;

  // Writing through a mapping of the cache. A supplied page is mapped read-only regardless of the
  // window's permissions, so the first write faults and asks the pager where the bytes will go
  // before proceeding, which is where a file system extends a chain or reports a full volume. See
  // services/files.md.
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

  // The page is present and readable, but still not writable. That costs one request covering the
  // run of pages the write found in the same state.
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

  // Writeback: a copy of the written pages and one bit per page saying which, as a pager passes to
  // a block driver.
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

  // The page must request again. That shows the collect reached through the reverse map and removed
  // write access from this mapping, rather than only clearing a bit the mapping never saw; a page
  // left writable would take no fault, send no request, and leave the responder below with nothing
  // to answer.
  //
  // One page this time rather than two. Only written pages are collected, so the adjacent page
  // keeps its unused grant, and a run stops where the state changes.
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

  // Growing, as a file that grew does. Existing pages stay where they were, still shown by their
  // mapping; reaching the new ones needs a second mapping.
  written.resize(4 * kPagerPageSize);
  failures += *reinterpret_cast<const unsigned char *>(writtenAt + kPagerPageSize) != 0x72;

  auto grownVmar =
      desktop::base::VmarRef::reserve(desktop::kCurrentAddressSpace, 4 * kPagerPageSize);
  auto grownAt = grownVmar.map(written, 4 * kPagerPageSize, desktop::MemoryPermissions::kRead);
  failures += *reinterpret_cast<const unsigned char *>(grownAt) != 0x5a;

  // A pageset cannot shrink. A mapping keeps its window, so removed pages would leave addresses
  // inside it that no longer resolve.
  failures +=
      desktop::base::pagesetResize(written, kPagerPageSize) != desktop::SystemCallError::kInvalid;

  failures +=
      desktop::base::pagerDetachPageset(pager, written) != desktop::SystemCallError::kSuccess;
  noneCount = 1;
  failures +=
      desktop::base::portWait(port, &none, &noneCount, 0) != desktop::SystemCallError::kSuccess;

  // A page nothing will ever produce, and the completion the pager is owed for the pageset it can
  // stop tracking.
  auto broken = pager.createPageset(kKey + 3, kPagerPageSize);
  failures += desktop::base::pagerFailPages(pager, broken, 0, kPagerPageSize,
                                            desktop::SystemCallError::kUnexpected) !=
              desktop::SystemCallError::kSuccess;
  failures +=
      desktop::base::pagerDetachPageset(pager, target) != desktop::SystemCallError::kSuccess;

  desktop::PortPacket complete{};
  size_t completeCount = 1;
  auto completed =
      desktop::base::portWait(port, &complete, &completeCount, desktop::kDeadlineNever);
  failures += (completed != desktop::SystemCallError::kSuccess) || (completeCount != 1) ||
              (complete.type != desktop::PortPacket::Type::kPager) || (complete.key != kKey) ||
              (complete.pager.command != desktop::PagerCommand::kComplete);

  debugf("Userspace pager checks: %s.\n", failures ? "failed" : "passed");
  return failures;
}

// Reads the boot archive and maps memory the system never allocated.
//
// The kernel keeps the archive as a pageset rather than a copy, so this reads the bytes the kernel
// read at boot rather than a duplicate, which is why the mapping below is read-only.
static int readBootArchive() {
  constexpr size_t kPageSize = 0x1000;

  desktop::PagesetHandle archive;
  auto error = desktop::base::pagesetBootArchive(&archive);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetBootArchive failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::ObjectInfo described;
  error = desktop::base::objectInfo(archive, &described);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("objectInfo failed with %ld.\n", static_cast<long>(error));
    return 1;
  }
  auto extent = static_cast<size_t>(described.pageset.size);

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
  request.protection = desktop::MemoryPermissions::kRead;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = archive;

  uintptr_t start = 0;
  error = desktop::base::vmarMap(&request, &start);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Mapping the boot archive failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // The handle has no kWrite, so no mapping could change what every other reader of the archive
  // sees; the rights system enforces what sharing the archive requires.
  desktop::VmarMapRequest writable = request;
  writable.protection = desktop::MemoryPermissions::kReadWrite;
  uintptr_t nowhere = 0;
  debugf("Mapping the boot archive writable: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&writable, &nowhere)));

  // The archive's pages are at a physical address the kernel was given rather than allocated, but
  // they are RAM reachable by the direct map, so an uncached view is refused as for memory a
  // program allocated. The attribute is for pagesets over non-memory, such as device registers,
  // which no program can create itself.
  desktop::VmarMapRequest uncached = request;
  uncached.cache = desktop::MemoryCache::kStrongUncacheable;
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

  // What the build packs. Every count below derives from this, so adding a program to the archive
  // means adding one line here rather than updating a set of numbers too.
  //
  // The programs are those needed to mount the system volume, plus the Logger. There is no
  // /Desktop/Apps entry: this program runs from the volume, since the archive ends at a mounted
  // volume and everything after is the install. So are the manifests: a driver whose program is on
  // the volume is declared there, and the Device Manager reads it at rescan.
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
      "/Desktop/Services/Nvme",
      "/Desktop/Services/Xhci",
      "/Desktop/Services/UsbStorage",
      "/Desktop/Services/VirtioBlock",
#ifdef __x86_64__
      // The ACPI service, on this architecture only. It is in the archive, not only on the volume,
      // since every device the namespace describes depends on it, including the PCI host bridge the
      // system disk is behind.
      "/Desktop/Services/Acpi",
      // The RAM disk driver, whose disks can hold the system volume. Only the PC's loader places
      // disks in memory.
      "/Desktop/Services/RamDisk",
#endif
      "/Desktop/Manifests/Packages/logger.json",
      "/Desktop/Manifests/Packages/terminal.json",
      "/Desktop/Manifests/Packages/compositor.json",
      "/Desktop/Manifests/Packages/devicemanager.json",
      "/Desktop/Manifests/Packages/volumes.json",
      "/Desktop/Manifests/Packages/fatfs.json",
      "/Desktop/Manifests/Packages/desktopfs.json",
      "/Desktop/Manifests/Packages/vfs.json",
      "/Desktop/Manifests/Packages/pcibus.json",
      "/Desktop/Manifests/Packages/ahci.json",
      "/Desktop/Manifests/Packages/atadisk.json",
      "/Desktop/Manifests/Packages/nvme.json",
#ifdef __x86_64__
      "/Desktop/Manifests/Packages/acpi.json",
      "/Desktop/Manifests/Packages/ramdisk.json",
#endif
      "/Desktop/Manifests/Packages/xhci.json",
      "/Desktop/Manifests/Packages/usbstorage.json",
      "/Desktop/Manifests/Packages/virtioblock.json",
      "/Desktop/Settings/System/Boot.schema.json",
      "/Desktop/Settings/System/Log.schema.json",
      // The system volume's seal, which the namespace selects /Desktop by.
      "/Desktop/System/System.seal",
  };

  constexpr size_t kExpectedCount = sizeof(kExpectedPaths) / sizeof(kExpectedPaths[0]);
  if (reader.count() != kExpectedCount) {
    debugf("The boot archive should contain %llu files.\n",
           static_cast<unsigned long long>(kExpectedCount));
    return 1;
  }

  // Every directory those paths name, holding exactly as many files as they name, which catches
  // unexpected files as well as missing ones.
  constexpr std::string_view kDirectories[] = {
      "/Desktop/Apps",
      "/Desktop/Libraries",
      "/Desktop/Services",
      "/Desktop/Manifests/Packages",
      "/Desktop/Settings/System",
      "/Desktop/System",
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

  // Packages are below Manifests rather than directly in it, a distinction the non-recursive
  // directory walk must preserve.
  if (reader.filesIn("/Desktop/Manifests").begin() != reader.filesIn("/Desktop/Manifests").end()) {
    debugf("/Desktop/Manifests unexpectedly has a direct file.\n");
    return 1;
  }

  desktop::BootArchive::File image;
  if (!reader.find("/Desktop/Services/Loader", image)) {
    debugf("The boot archive does not contain /Desktop/Services/Loader.\n");
    return 1;
  }

  // The names would be present even without the payloads, so read one. The Loader is the one image
  // the kernel reads from this archive, stored as an ELF image at the offset the header gives.
  // Finding its magic confirms a binary payload arrived intact rather than just a name and zeros.
  auto beginsWithElf = !memcmp(image.data, "\177ELF", 4);
  debugf("The image the Loader was started from %s with the ELF magic.\n",
         beginsWithElf ? "begins" : "does not begin");
  return beginsWithElf ? 0 : 1;
}

// Reads the devices the kernel found.
//
// The table is built from ACPI on the PC and from the flattened devicetree on the virt board, and
// nothing below can tell which: a device is a name, identifiers, register windows and interrupts
// either way, which is why the table exists. So this checks the structure rather than the contents,
// and prints names and identifiers so a reader can check the machine was described as expected.
static int readDeviceTable() {
  constexpr size_t kPageSize = 0x1000;

  desktop::PagesetHandle table;
  auto error = desktop::base::pagesetDeviceTable(&table);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetDeviceTable failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  desktop::ObjectInfo described;
  error = desktop::base::objectInfo(table, &described);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("objectInfo failed with %ld.\n", static_cast<long>(error));
    return 1;
  }
  auto extent = static_cast<size_t>(described.pageset.size);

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
  request.protection = desktop::MemoryPermissions::kRead;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = table;

  uintptr_t start = 0;
  error = desktop::base::vmarMap(&request, &start);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("Mapping the device table failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Refused, as for the boot archive's handle: every caller gets the same pageset, so a writable
  // mapping would change what every other reader sees.
  desktop::VmarMapRequest writable = request;
  writable.protection = desktop::MemoryPermissions::kReadWrite;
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

  // A device with no identifiers could never be matched, and the builder should omit such devices
  // rather than offer them to every driver.
  for (auto device : devices) {
    if (device.identifiers.begin() == device.identifiers.end()) {
      debugf("  %.*s has no identifiers.\n", static_cast<int>(device.name.size()),
             device.name.data());
      return 1;
    }
  }

  // Looking up the first device's first identifier must find that device, since find searches in
  // table order and nothing earlier can match it.
  auto first = devices.node(0);
  auto identifier = *first.identifiers.begin();
  desktop::DeviceTable::Node found;
  if (!devices.find(identifier, found) || (found.index != first.index)) {
    debugf("Looking up %.*s did not find the device that claims it.\n",
           static_cast<int>(identifier.size()), identifier.data());
    return 1;
  }

  // The reader rejects a blob that does not contain the table it claims, rather than reading past
  // the end.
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
// Rights belong to the handle, not the object, so the same pageset can be accessed differently
// through different handles. handleDuplicate is the only way to create a weaker handle, and its
// restriction is the point: rights only decrease, so no handle can produce one permitting more than
// itself.
//
// The reservations make the address space case worthwhile. A VMAR handle inherits the rights of the
// address space handle it was reserved through, so weakening an address space handle weakens
// everything built under it, which is what makes it safe to hand one out.
static int useHandleRights() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kExtent = 4 * kPageSize;

  desktop::PagesetHandle pageset;
  auto error = desktop::base::pagesetCreate(kExtent, 0, &pageset);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Every right the pageset handle has except kWrite and kAlloc. Duplicating with exactly the
  // original's rights is allowed and common; this requests fewer.
  //
  // The rights are PagesetRights because the handle is a PagesetHandle, and the typed
  // handleDuplicate rejects other kinds' rights at compile time:
  // desktop::ProcessRights::kControl here would not compile, which is why each kind has its
  // own enumeration.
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

  // Requesting a right the source lacks. The original has every pageset right, so what makes this
  // refusable is that the weak handle is the one being duplicated.
  desktop::PagesetHandle stronger;
  debugf("Duplicating the weak handle back up to writable: %ld.\n",
         static_cast<long>(desktop::base::handleDuplicate(
             weak, kReadOnlyRights | desktop::PagesetRights::kWrite, &stronger)));

  // A handle that cannot be duplicated, created by duplicating one that can.
  desktop::PagesetHandle terminal;
  error = desktop::base::handleDuplicate(pageset, desktop::PagesetRights::kRead, &terminal);
  if (error == desktop::SystemCallError::kSuccess) {
    desktop::PagesetHandle again;
    debugf("Duplicating a handle that has no duplicate right: %ld.\n",
           static_cast<long>(
               desktop::base::handleDuplicate(terminal, desktop::PagesetRights::kRead, &again)));

    desktop::base::handleClose(terminal);
  }

  // Both handles refer to the same pageset, so this is refused for missing rights, not because of
  // the object: pagesetAlloc through the original works before and after.
  debugf("Allocating through the weak handle: %ld, and through the original: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(weak, 0, kExtent)),
         static_cast<long>(desktop::base::pagesetAlloc(pageset, 0, kExtent)));

  // Room for several mappings, so the refused one below is refused for its rights and the allowed
  // one has space.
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
  request.protection = desktop::MemoryPermissions::kRead;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = weak;

  // Read-only through the weak handle is allowed; read-write is not. The VMAR is the same, so only
  // the pageset handle's rights differ.
  uintptr_t mapped = 0;
  debugf("Mapping the weak handle readable: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&request, &mapped)));

  desktop::VmarMapRequest rejected = request;
  rejected.protection = desktop::MemoryPermissions::kReadWrite;
  uintptr_t nowhere = 0;
  auto refused = desktop::base::vmarMap(&rejected, &nowhere);

  rejected.pageset = pageset;
  auto allowed = desktop::base::vmarMap(&rejected, &nowhere);
  debugf("Mapping it writable: %ld, and the original writable: %ld.\n", static_cast<long>(refused),
         static_cast<long>(allowed));

  // An address space handle that cannot be used for executable memory. Reservations made through it
  // inherit that, so the refusal below comes from the VMAR handle rather than the pageset, which
  // has kExecute throughout.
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
  executable.protection = desktop::MemoryPermissions::kReadExecute;
  executable.cache = desktop::MemoryCache::kWriteBack;
  executable.pageset = pageset;

  debugf("Mapping executable memory in a reservation that inherited no execute right: %ld.\n",
         static_cast<long>(desktop::base::vmarMap(&executable, &nowhere)));

  executable.protection = desktop::MemoryPermissions::kReadWrite;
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

// Exercises the reserved handles, the three constants naming what this process already runs inside.
//
// The point is what they refuse. None occupies a handle table slot, so the three calls needing one
// reject them; duplicating is how a caller gets an ordinary handle to use instead.
static int useReservedHandles() {
  // kInvalid (EINVAL, 22): there is no reference to release.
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

  // The same refusal twice more. A binding is recorded against the handle it was made through, and
  // sending a message moves a handle out of the sender's table; a reserved value can take part in
  // neither.
  desktop::Handle sent = desktop::kCurrentProcess;
  debugf("Waiting on one, and sending one: %ld, %ld.\n",
         static_cast<long>(desktop::base::objectWaitAsync(desktop::kCurrentThread, port, 0,
                                                          desktop::kSignalReady, 0)),
         static_cast<long>(desktop::base::channelWrite(first, nullptr, 0, &sent, 1)));

  // What a caller does instead: the duplicate is an ordinary handle, so threadCreate accepts it as
  // it does kCurrentProcess, and it must be closed.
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

  // The one reserved handle that differs per thread: every thread uses the same constant and gets a
  // different number.
  desktop::ObjectInfo described;
  error = desktop::base::objectInfo(desktop::kCurrentThread, &described);
  debugf("This thread is %llu, read through the reserved handle: %ld.\n",
         static_cast<unsigned long long>(described.id), static_cast<long>(error));

  desktop::base::handleClose(port);
  desktop::base::handleClose(first);
  desktop::base::handleClose(second);
  return 0;
}

// Sets this thread's latency class through each value and back to normal, and checks a value that
// is not a class is refused. Which state the processor runs in is not visible here: QEMU describes
// no performance states.
static int setThreadLatency() {
  for (auto latency : {desktop::ThreadLatency::kInteractive, desktop::ThreadLatency::kBackground,
                       desktop::ThreadLatency::kNormal}) {
    auto error = desktop::base::threadSetLatency(latency);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("Setting latency class %d failed with %ld.\n", static_cast<int>(latency),
             static_cast<long>(error));
      return 1;
    }
  }

  // The register carries any value, so the kernel must refuse what the enumeration does not name.
  auto error = desktop::base::threadSetLatency(static_cast<desktop::ThreadLatency>(3));
  if (error != desktop::SystemCallError::kInvalid) {
    debugf("Latency class 3 returned %ld rather than kInvalid.\n", static_cast<long>(error));
    return 1;
  }
  return 0;
}

// The process list entry for one process, by its ID. False if it is not listed.
static bool listedProcess(uint64_t id, desktop::ProcessListEntry &entry) {
  size_t reported = 1;
  return (desktop::base::processList(id, &entry, &reported) ==
          desktop::SystemCallError::kSuccess) &&
         reported && (entry.id == id);
}

// The thread list entry for one thread of a process. False if it is not listed.
static bool listedThread(uint64_t process, uint64_t id, desktop::ThreadListEntry &entry) {
  size_t reported = 1;
  return (desktop::base::threadList(process, id, &entry, &reported) ==
          desktop::SystemCallError::kSuccess) &&
         reported && (entry.id == id);
}

// The object ID behind a handle, or zero if it cannot be described.
static uint64_t idOf(desktop::Handle handle) {
  desktop::ObjectInfo info;
  return (desktop::base::objectInfo(handle, &info) == desktop::SystemCallError::kSuccess) ? info.id
                                                                                          : 0;
}

// Sets a process's priority, which the suite does to an empty child of its own so it never runs
// lowered itself. Lowering needs only the right to end the process; raising above normal needs
// authority the suite does not hold, and a process may not raise itself at all without it.
static int setProcessPriority() {
  int failures = 0;
  auto expect = [&](const char *check, desktop::SystemCallError actual,
                    desktop::SystemCallError expected) {
    if (actual != expected) {
      debugf("  %s returned %ld, expected %ld.\n", check, static_cast<long>(actual),
             static_cast<long>(expected));
      ++failures;
    }
  };

  constexpr char kName[] = "PriorityTest";
  desktop::ProcessHandle child;
  desktop::AddressSpaceHandle space;
  if (desktop::base::processCreate(kName, sizeof(kName) - 1, nullptr, 0, &child, &space) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  processCreate failed.\n");
    return 1;
  }

  auto id = idOf(child);
  auto expectListed = [&](const char *when, desktop::ProcessPriority priority) {
    desktop::ProcessListEntry entry = {};
    if (!listedProcess(id, entry) || (entry.priority != static_cast<uint8_t>(priority))) {
      debugf("  %s, the child was listed at %u, expected %u.\n", when,
             static_cast<unsigned>(entry.priority), static_cast<unsigned>(priority));
      ++failures;
    }
  };

  expectListed("at first", desktop::ProcessPriority::kNormal);

  expect("lowering the child to idle",
         desktop::base::processSetPriority(child, desktop::ProcessPriority::kIdle, {}),
         desktop::SystemCallError::kSuccess);
  expectListed("lowered", desktop::ProcessPriority::kIdle);

  // Raising another process back to normal needs no authority: normal is where every process
  // starts.
  expect("restoring the child to normal",
         desktop::base::processSetPriority(child, desktop::ProcessPriority::kNormal, {}),
         desktop::SystemCallError::kSuccess);
  expectListed("restored", desktop::ProcessPriority::kNormal);

  expect("raising the child without authority",
         desktop::base::processSetPriority(child, desktop::ProcessPriority::kHigh, {}),
         desktop::SystemCallError::kAccessDenied);

  // A handle of another kind where the System handle goes.
  expect("raising the child through a handle that is not a System handle",
         desktop::base::processSetPriority(child, desktop::ProcessPriority::kHigh,
                                           desktop::SystemHandle(static_cast<uint64_t>(space))),
         desktop::SystemCallError::kBadFile);
  expectListed("after the refused raises", desktop::ProcessPriority::kNormal);

  // The register carries any value, so the kernel must refuse what the enumeration does not name:
  // 1 falls between kIdle and kLow, and 8 is the kernel's own critical level.
  for (auto value : {1u, 8u}) {
    expect(
        "an unnamed priority",
        desktop::base::processSetPriority(child, static_cast<desktop::ProcessPriority>(value), {}),
        desktop::SystemCallError::kInvalid);
  }

  desktop::ProcessHandle observer;
  if (desktop::base::handleDuplicate(child, desktop::ProcessRights::kObserve, &observer) ==
      desktop::SystemCallError::kSuccess) {
    expect("lowering through a handle without kTerminate",
           desktop::base::processSetPriority(observer, desktop::ProcessPriority::kIdle, {}),
           desktop::SystemCallError::kAccessDenied);
    desktop::base::handleClose(observer);
  } else {
    ++failures;
  }

  // Setting itself to where it already is raises nothing; going above it does.
  expect("setting this process to normal",
         desktop::base::processSetPriority(desktop::kCurrentProcess,
                                           desktop::ProcessPriority::kNormal, {}),
         desktop::SystemCallError::kSuccess);
  expect("raising this process without authority",
         desktop::base::processSetPriority(desktop::kCurrentProcess,
                                           desktop::ProcessPriority::kAboveNormal, {}),
         desktop::SystemCallError::kAccessDenied);

  desktop::base::handleClose(child);
  desktop::base::handleClose(space);
  return failures;
}

// Sets a thread's priority within its process. A created thread that is never started shows the
// levels without ever running below the suite, and the calling thread covers a running thread being
// moved and put back.
static int setThreadPriority() {
  int failures = 0;
  auto expect = [&](const char *check, desktop::SystemCallError actual,
                    desktop::SystemCallError expected) {
    if (actual != expected) {
      debugf("  %s returned %ld, expected %ld.\n", check, static_cast<long>(actual),
             static_cast<long>(expected));
      ++failures;
    }
  };

  constexpr char kName[] = "ThreadPriorityTest";
  desktop::ProcessHandle child;
  desktop::AddressSpaceHandle space;
  if (desktop::base::processCreate(kName, sizeof(kName) - 1, nullptr, 0, &child, &space) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  processCreate failed.\n");
    return 1;
  }

  // Never started, so neither address is ever used.
  desktop::ThreadHandle thread;
  if (desktop::base::threadCreate(child, reinterpret_cast<void *>(0x10000),
                                  reinterpret_cast<void *>(0x20000), nullptr,
                                  &thread) != desktop::SystemCallError::kSuccess) {
    debugf("  threadCreate failed.\n");
    desktop::base::handleClose(child);
    desktop::base::handleClose(space);
    return 1;
  }

  auto processId = idOf(child);
  auto threadId = idOf(thread);

  // The child is at normal, level 4: three below is 1, and eight below is clamped to 0.
  struct Step {
    desktop::ThreadPriority priority;
    int32_t relative;
    uint8_t absolute;
  };
  for (auto step :
       {Step{desktop::ThreadPriority::kLow, -3, 1}, Step{desktop::ThreadPriority::kIdle, -8, 0},
        Step{desktop::ThreadPriority::kNormal, 0, 4}}) {
    expect("setting the unstarted thread's priority",
           desktop::base::threadSetPriority(thread, step.priority),
           desktop::SystemCallError::kSuccess);

    desktop::ThreadListEntry entry = {};
    if (!listedThread(processId, threadId, entry) || (entry.priority != step.relative) ||
        (entry.absolutePriority != step.absolute)) {
      debugf("  the thread was listed at %d (%u), expected %d (%u).\n",
             static_cast<int>(entry.priority), static_cast<unsigned>(entry.absolutePriority),
             static_cast<int>(step.relative), static_cast<unsigned>(step.absolute));
      ++failures;
    }
  }

  expect("an unnamed thread priority",
         desktop::base::threadSetPriority(thread, static_cast<desktop::ThreadPriority>(3)),
         desktop::SystemCallError::kInvalid);

  desktop::ThreadHandle named;
  if (desktop::base::handleDuplicate(thread, desktop::ThreadRights::kTransfer, &named) ==
      desktop::SystemCallError::kSuccess) {
    expect("setting a priority through a handle without kSetPriority",
           desktop::base::threadSetPriority(named, desktop::ThreadPriority::kLow),
           desktop::SystemCallError::kAccessDenied);
    desktop::base::handleClose(named);
  } else {
    ++failures;
  }

  // Ending the child claims the thread that never started.
  desktop::base::processTerminate(child, 0);
  desktop::base::handleClose(thread);
  desktop::base::handleClose(child);
  desktop::base::handleClose(space);

  // This thread, while it runs: lowered, given up the processor, and put back. The yield requeues
  // it at the level it was moved to, and returns once that level's turn comes.
  expect("lowering this thread",
         desktop::base::threadSetPriority(desktop::kCurrentThread, desktop::ThreadPriority::kLow),
         desktop::SystemCallError::kSuccess);
  expect("yielding while lowered", desktop::base::threadYield(),
         desktop::SystemCallError::kSuccess);
  expect(
      "restoring this thread",
      desktop::base::threadSetPriority(desktop::kCurrentThread, desktop::ThreadPriority::kNormal),
      desktop::SystemCallError::kSuccess);

  desktop::ThreadListEntry self = {};
  auto selfId = idOf(desktop::kCurrentThread);
  if (!listedThread(static_cast<uint64_t>(getpid()), selfId, self) || self.priority) {
    debugf("  this thread was listed at %d after being restored.\n",
           static_cast<int>(self.priority));
    ++failures;
  }

  return failures;
}

// Waits for a single packet. portWait is vectored, and most checks below concern one packet at a
// time.
static desktop::SystemCallError waitOne(desktop::PortHandle port, desktop::PortPacket &packet,
                                        int64_t timeout) {
  size_t count = 1;
  return desktop::base::portWait(port, &packet, &count, deadlineIn(timeout));
}

// Exercises ports: the queue, the order packets leave it, the two rights a port handle can carry,
// and the limit on queued packets.
//
// Everything here is one thread, so the port is never empty when a packet is expected. The blocking
// waits are the ones with a timeout on an empty port, which exercises the whole mechanism: the
// thread is descheduled and its timer wakes it.
static int usePort() {
  desktop::PortHandle port;
  auto error = desktop::base::portCreate(&port);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("portCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created port %llu.\n", static_cast<unsigned long long>(static_cast<uint64_t>(port)));

  // Three packets in, three out. The keys are opaque to the kernel, so the order below shows only
  // the queue's behavior.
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

  // Several at once, as a waiter with a backlog would: the call waits for the first and takes
  // whatever else is queued, so collecting five costs one call. Requesting more than are queued
  // returns what there is.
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
  error = desktop::base::portWait(port, batch, &batched, desktop::kDeadlineNever);
  debugf("Asking for 8 packets with 5 queued: %ld, got %llu.\n", static_cast<long>(error),
         static_cast<unsigned long long>(batched));

  // Space for no packets is rejected rather than waited on, since such a call could never report
  // one. kInvalid (EINVAL, 22).
  size_t none = 0;
  debugf("Asking for no packets at all: %ld.\n",
         static_cast<long>(desktop::base::portWait(port, batch, &none, 0)));

  // Nothing queued. A zero timeout takes what is there without waiting, so this returns immediately
  // with kNotReady (EAGAIN, 11).
  desktop::PortPacket nothing{};
  debugf("Polling an empty port: %ld.\n", static_cast<long>(waitOne(port, nothing, 0)));

  // The same on an empty port with a timeout, which really blocks: the thread is descheduled and
  // woken by its timer. The elapsed time shows it waited.
  timespec before;
  timespec after;
  clock_gettime(CLOCK_MONOTONIC, &before);
  auto timedOut = waitOne(port, nothing, 50000);
  clock_gettime(CLOCK_MONOTONIC, &after);

  auto elapsed =
      ((after.tv_sec - before.tv_sec) * 1000000ll) + ((after.tv_nsec - before.tv_nsec) / 1000ll);
  debugf("Waiting 50000 microseconds for a packet nobody sent: %ld, after %lld.\n",
         static_cast<long>(timedOut), static_cast<long long>(elapsed));

  // And the wait above released its registration. A port is a counting object, and a wait registers
  // for one count before blocking; a timeout that kept it would leave this packet unreported and
  // every later one delayed by one.
  desktop::PortPacket afterTimeout{};
  afterTimeout.key = 99;
  auto sent = desktop::base::portSend(port, &afterTimeout);
  desktop::PortPacket recovered{};
  auto took = waitOne(port, recovered, 0);
  debugf("Sending one after the timeout -- send: %ld, take: %ld, key %lld.\n",
         static_cast<long>(sent), static_cast<long>(took), static_cast<long long>(recovered.key));

  // Every type except kUser belongs to the kernel, and a program sending one is refused, so it
  // cannot forge a packet a waiter would trust. kInvalid (EINVAL, 22).
  desktop::PortPacket forged{};
  forged.key = 4;
  forged.type = desktop::PortPacket::Type::kSignal;
  debugf("Sending a packet the kernel reserves: %ld.\n",
         static_cast<long>(desktop::base::portSend(port, &forged)));

  // The two parts of a port handle's permissions, each granted without the other, as a server does:
  // it keeps the handle that can wait and hands out ones that can only send.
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

  // Sending through the send handle works and waiting on it does not, and the reverse for the wait
  // handle. All three refer to the same port, so only their rights differ. kAccessDenied (EACCES,
  // 13).
  debugf("Through the send handle -- send: %ld, wait: %ld.\n",
         static_cast<long>(desktop::base::portSend(sender, &packet)),
         static_cast<long>(waitOne(sender, nothing, 0)));

  debugf("Through the wait handle -- send: %ld, wait: %ld.\n",
         static_cast<long>(desktop::base::portSend(waiter, &packet)),
         static_cast<long>(waitOne(waiter, nothing, 0)));

  // Filling it. A port holds a bounded number of packets, so a sender outrunning its reader is told
  // rather than consuming kernel memory. The limit is not part of the interface, so this looks for
  // the refusal rather than a specific count.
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

  // Room again once something is taken off, so a full port is a state the sender can act on, not a
  // failure.
  desktop::PortPacket drained{};
  debugf("Taking one off: %ld, key %llu. Sending again: %ld.\n",
         static_cast<long>(waitOne(port, drained, -1)),
         static_cast<unsigned long long>(drained.key),
         static_cast<long>(desktop::base::portSend(port, &packet)));

  // Packets still queued are freed with the port, when its last handle closes.
  debugf("Closing them: %ld, %ld, %ld.\n", static_cast<long>(desktop::base::handleClose(sender)),
         static_cast<long>(desktop::base::handleClose(waiter)),
         static_cast<long>(desktop::base::handleClose(port)));

  return 0;
}

// Exercises channels: the queue at each end, its limit, channel handle rights, and what a channel
// has that a port does not: messages carrying handles, which leave the sender's table and arrive in
// the receiver's.
//
// One process holds both ends here, so a transfer moves a handle within one table rather than
// between address spaces. The mechanism is the same either way: the receiving table is the one the
// call is made against.
// A descriptor holding a kernel handle, as a dma-buf descriptor holds a buffer on Linux: the
// descriptor stands for the handle, is not a stream, and gives back a working handle to the same
// object. See user-include/base/files.h.
static int useHandleDescriptors() {
  const auto *files = desktop::base::fileOperations();
  if (!files || !files->wrapHandle || !files->readHandle) {
    debugf("  the file library has no handle descriptors.\n");
    return 1;
  }

  desktop::ChannelHandle first;
  desktop::ChannelHandle second;
  if (desktop::base::channelCreate(&first, &second) != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  int failures = 0;
  int descriptor = -1;
  if (files->wrapHandle(first, desktop::HandleRights(desktop::ChannelRights::kAll), &descriptor)) {
    debugf("  wrapping a channel failed.\n");
    desktop::base::handleClose(second);
    return 1;
  }

  // A duplicate is the same descriptor: one identity for both, and neither can be read or seeked.
  auto copy = dup(descriptor);
  struct stat original{};
  struct stat duplicate{};
  failures += (copy < 0) || fstat(descriptor, &original) || fstat(copy, &duplicate) ||
              (original.st_ino != duplicate.st_ino) || !S_ISREG(original.st_mode);
  char byte = 0;
  failures += (read(descriptor, &byte, 1) != -1);
  failures += (lseek(descriptor, 0, SEEK_SET) != -1) || (errno != ESPIPE);

  // What it gives back is the channel: a message written through it arrives at the other end.
  desktop::Handle held;
  desktop::HandleRights rights;
  if (files->readHandle(copy, &held, &rights)) {
    debugf("  reading the handle back failed.\n");
    ++failures;
  } else {
    desktop::ChannelHandle through(static_cast<uint64_t>(held));
    const char message[] = "held";
    char buffer[8] = {};
    size_t size = sizeof(buffer);
    size_t handles = 0;
    failures += desktop::base::channelWrite(through, message, sizeof(message), nullptr, 0) !=
                desktop::SystemCallError::kSuccess;
    failures += (desktop::base::channelRead(second, buffer, &size, nullptr, &handles) !=
                 desktop::SystemCallError::kSuccess) ||
                strcmp(buffer, message);
    desktop::base::handleClose(through);
  }

  // A descriptor that holds no handle has none to give.
  failures += !files->readHandle(STDOUT_FILENO, &held, &rights);

  close(descriptor);
  close(copy);
  desktop::base::handleClose(second);
  if (failures) {
    desktop::base::logError("Handle descriptors: %d failed check(s).", failures);
  }
  return failures;
}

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

  // One message each way. A channel is bidirectional, so its ends differ only in which queue each
  // reads.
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

  // An empty message. Neither payload nor handles are required, so its content is only that it
  // arrived.
  size = 0;
  handles = 0;
  error = desktop::base::channelWrite(first, nullptr, 0, nullptr, 0);
  received = desktop::base::channelRead(second, nullptr, &size, nullptr, &handles);
  debugf("An empty message -- wrote %ld, read %ld: %llu bytes, %llu handles.\n",
         static_cast<long>(error), static_cast<long>(received),
         static_cast<unsigned long long>(size), static_cast<unsigned long long>(handles));

  // Three in, three out. Messages keep their boundaries and order: the result is the third write,
  // not the tail of a stream.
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

  // Nothing queued and the other end still open, so this means nothing yet rather than peer closed.
  // kNotReady (EAGAIN, 11).
  size = sizeof(buffer);
  handles = 0;
  debugf("Reading an empty channel: %ld.\n",
         static_cast<long>(desktop::base::channelRead(second, buffer, &size, nullptr, &handles)));

  // Partial reads are not allowed: a too-small buffer leaves the message queued and reports the
  // size needed. kBufferTooSmall (EOVERFLOW, 75).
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

  // The message survived the refusal, so reading again with the required size succeeds.
  received = desktop::base::channelRead(second, buffer, &size, nullptr, &handles);
  debugf("Asking again with %llu: %ld, \"%s\".\n", static_cast<unsigned long long>(sizeof(large)),
         static_cast<long>(received), buffer);

  // The interface's two stated limits. Neither pointer is examined, since out-of-limit requests are
  // rejected before anything is read. kInvalid (EINVAL, 22).
  desktop::Handle none[1] = {};
  debugf("Writing 65537 bytes: %ld. Writing 65 handles: %ld.\n",
         static_cast<long>(desktop::base::channelWrite(first, buffer, 65537, nullptr, 0)),
         static_cast<long>(desktop::base::channelWrite(first, nullptr, 0, none, 65)));

  // A handle in a message. The pageset enters with the sender's message and leaves with the
  // receiver's read, and its value here no longer refers to anything afterward.
  desktop::PagesetHandle pageset;
  error = desktop::base::pagesetCreate(0x1000, 0, &pageset);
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

  // The read reports the handle's type and rights, which nothing else a receiver can call reports.
  // kPageset is 3, and all pageset rights are 0x7f.
  debugf("It names type %lu and permits %#llx.\n", static_cast<unsigned long>(delivered[0].type),
         static_cast<unsigned long long>(static_cast<uint64_t>(delivered[0].rights)));

  // What the sender lost and the receiver gained: the old value refers to nothing (kBadFile, 9),
  // and the new one still refers to the pageset, as allocating into it shows.
  auto arrived = desktop::PagesetHandle(static_cast<uint64_t>(delivered[0].handle));
  debugf("Closing the handle that was sent: %ld. Allocating through the one that arrived: %ld.\n",
         static_cast<long>(desktop::base::handleClose(pageset)),
         static_cast<long>(desktop::base::pagesetAlloc(arrived, 0, 0x1000)));

  // Rights belong to the handle, so a weaker duplicate arrives weaker. Read and transfer only is
  // 0x0a.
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

  // A handle without the transfer right cannot be sent, and the refusal costs the sender nothing:
  // the handle is still here to close afterward. kAccessDenied (EACCES, 13).
  desktop::PagesetHandle untransferable;
  error = desktop::base::handleDuplicate(
      arrived,
      desktop::PagesetRights::kAll &
          ~(desktop::PagesetRights::kTransfer | desktop::PagesetRights::kRevoke),
      &untransferable);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("handleDuplicate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  carried[0] = untransferable;
  debugf("Sending a handle without the transfer right: %ld. Closing it afterwards: %ld.\n",
         static_cast<long>(desktop::base::channelWrite(first, nullptr, 0, carried, 1)),
         static_cast<long>(desktop::base::handleClose(untransferable)));

  // Neither end of a channel may be sent through it: the message would hold a reference to an end
  // whose queue holds the message, and neither would ever be released.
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

  // The two parts of a channel handle's permissions, each granted without the other, as a server
  // does with an accepted channel: it keeps what it needs and hands out an end that can only
  // communicate one way.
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

  // Filling one end. A channel holds a bounded number of messages, so a writer outrunning its
  // reader is told rather than consuming kernel memory. The limit is not part of the interface, so
  // this looks for the refusal rather than a specific count.
  int queued = 0;
  for (;;) {
    error = desktop::base::channelWrite(first, &queued, sizeof(queued), nullptr, 0);
    if (error != desktop::SystemCallError::kSuccess) {
      break;
    }

    ++queued;
  }

  debugf("Filling one end: %d messages queued, then %ld.\n", queued, static_cast<long>(error));

  // Room again once something is taken off, so a full channel is a state the writer can act on, not
  // a failure.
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

  // What happens to the remaining end. A fresh channel, since the one above is full of unread
  // messages.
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

  // Already-written messages can still be read. Only once all are taken does the channel report the
  // peer gone: kPeerClosed (EPIPE, 32).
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

// channelReceive's modes: a peek leaves the message, a partial read takes the front of it and
// leaves the rest at the head, a mark stops partial reads, a message with handles is never split,
// and a truncated read drops what did not fit. objectInfo counts what is queued.
static int useChannelReceive() {
  desktop::ChannelHandle writer;
  desktop::ChannelHandle reader;
  if (desktop::base::channelCreate(&writer, &reader) != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  int failures = 0;
  auto check = [&](bool passed, const char *what) {
    if (!passed) {
      desktop::base::logError("channelReceive: %s.", what);
      ++failures;
    }
  };

  char buffer[64] = {};
  desktop::HandleInfo received[2] = {};
  auto receive = [&](desktop::ChannelReadMode mode, size_t size,
                     desktop::ChannelReceiveArguments &arguments) {
    arguments = {};
    arguments.bytes = buffer;
    arguments.size = size;
    arguments.handles = received;
    arguments.handleCount = 2;
    arguments.mode = mode;
    return desktop::base::channelReceive(reader, &arguments);
  };

  auto queued = [&]() {
    desktop::ObjectInfo info{};
    (void)desktop::base::objectInfo(reader, &info);
    return info.channel;
  };

  desktop::ChannelReceiveArguments arguments{};
  check(receive(desktop::ChannelReadMode::kPartial, 4, arguments) ==
            desktop::SystemCallError::kNotReady,
        "an empty channel did not read as not ready");

  const char first[] = "abcdefgh";
  const char second[] = "ij";
  (void)desktop::base::channelWrite(writer, first, 8, nullptr, 0);
  (void)desktop::base::channelWrite(writer, second, 2, nullptr, 0);
  check((queued().queuedMessages == 2) && (queued().queuedBytes == 10),
        "objectInfo did not count two messages of ten bytes");

  check((receive(desktop::ChannelReadMode::kPeek, 3, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (arguments.size == 3) && (arguments.messageSize == 8) && !memcmp(buffer, "abc", 3),
        "a peek did not copy the front of the head message");

  check((receive(desktop::ChannelReadMode::kPartial, 3, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (arguments.size == 3) && !memcmp(buffer, "abc", 3) && (queued().queuedBytes == 7) &&
            (queued().queuedMessages == 2),
        "a partial read did not take three bytes and leave the message");

  check((receive(desktop::ChannelReadMode::kPartial, 64, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (arguments.size == 5) && (arguments.messageSize == 5) && !memcmp(buffer, "defgh", 5),
        "a partial read did not finish the message without running into the next");

  // A whole read after a partial one takes what is left, and a too-small whole read still refuses.
  check((receive(desktop::ChannelReadMode::kPartial, 1, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (arguments.size == 1) && (buffer[0] == 'i'),
        "a one-byte partial read failed");
  check((receive(desktop::ChannelReadMode::kWhole, 64, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (arguments.size == 1) && (buffer[0] == 'j') && (queued().queuedMessages == 0),
        "a whole read did not take the rest of a partly read message");

  // A truncated read takes the message and drops the rest; the size says how much there was.
  (void)desktop::base::channelWrite(writer, first, 8, nullptr, 0);
  check((receive(desktop::ChannelReadMode::kTruncate, 2, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (arguments.size == 2) && (arguments.messageSize == 8) &&
            (queued().queuedMessages == 0) && (queued().queuedBytes == 0),
        "a truncated read did not take the message");

  // A message with a handle is taken whole or not at all.
  desktop::EventHandle mine;
  desktop::EventHandle theirs;
  if (desktop::base::eventCreate(&mine, &theirs) == desktop::SystemCallError::kSuccess) {
    desktop::Handle carried[] = {theirs};
    (void)desktop::base::channelWrite(writer, first, 8, carried, 1);
    check((receive(desktop::ChannelReadMode::kPartial, 4, arguments) ==
           desktop::SystemCallError::kBufferTooSmall) &&
              (arguments.messageSize == 8) && (arguments.messageHandles == 1) &&
              (queued().queuedMessages == 1),
          "a message with a handle was split");
    check((receive(desktop::ChannelReadMode::kPeek, 4, arguments) ==
           desktop::SystemCallError::kSuccess) &&
              (arguments.size == 4) && (arguments.handleCount == 0) &&
              (arguments.messageHandles == 1),
          "a peek at a message with a handle took it");
    check((receive(desktop::ChannelReadMode::kPartial, 8, arguments) ==
           desktop::SystemCallError::kSuccess) &&
              (arguments.size == 8) && (arguments.handleCount == 1) &&
              (received[0].type == desktop::ObjectType::kEvent),
          "a message with a handle that fit was not taken whole");
    if (arguments.handleCount) {
      desktop::base::handleClose(received[0].handle);
    }
    desktop::base::handleClose(mine);
  }

  // A mark stops partial reads and stays; a whole read takes it.
  (void)desktop::base::channelWrite(writer, nullptr, 0, nullptr, 0);
  (void)desktop::base::channelWrite(writer, second, 2, nullptr, 0);
  for (int pass = 0; pass < 2; ++pass) {
    check((receive(desktop::ChannelReadMode::kPartial, 4, arguments) ==
           desktop::SystemCallError::kSuccess) &&
              (arguments.size == 0) && (queued().queuedMessages == 2),
          "a partial read took a mark");
  }
  check((receive(desktop::ChannelReadMode::kWhole, 4, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (arguments.size == 0) && (queued().queuedMessages == 1),
        "a whole read did not take a mark");

  check(receive(static_cast<desktop::ChannelReadMode>(9), 4, arguments) ==
            desktop::SystemCallError::kInvalid,
        "an unknown mode was accepted");

  // Once the writer has gone, what it wrote can still be read in pieces, and then the end reports
  // it gone.
  desktop::base::handleClose(writer);
  check((receive(desktop::ChannelReadMode::kPartial, 1, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (buffer[0] == 'i'),
        "a partial read after the writer closed failed");
  check((receive(desktop::ChannelReadMode::kPartial, 4, arguments) ==
         desktop::SystemCallError::kSuccess) &&
            (buffer[0] == 'j'),
        "the rest after the writer closed was not read");
  check(receive(desktop::ChannelReadMode::kPartial, 4, arguments) ==
            desktop::SystemCallError::kPeerClosed,
        "a drained channel whose writer closed did not report it");

  desktop::base::handleClose(reader);
  return failures;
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

  // Read until the channel is empty, since a packet means data may be there, not that it certainly
  // is.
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

  // Neither has run yet: spawning queues a task rather than starting it, so both wait for the loop
  // below rather than running in the order written.
  desktop::base::timerSet(
      timer,
      desktop::base::systemDeadline(desktop::base::deadlineAfter(std::chrono::microseconds(30000))),
      0);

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

// Thrown from inside qsort, which is C and has no landing pads of its own.
static int abandonCompare(const void *, const void *) { throw SortAbandoned("comparator gave up"); }

// Exercises the RPC envelope and generated interface description over a real channel: a header and
// a Cap'n Proto payload in one message, with a handle carried in the channel's handle array rather
// than the payload.
//
// The identifier, ordinal and handle marshalling come from tools/capnpc-desktop.py reading
// testservice.capnp, so nothing here repeats a number the schema defines.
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
  if (auto error = desktop::base::pagesetCreate(0x1000, 0, &pageset);
      error != desktop::SystemCallError::kSuccess) {
    debugf("pagesetCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // A reply carrying attach's results. The pageset is not in the payload: put writes a marker into
  // the field the schema marks as a handle and appends the handle to the array the channel will
  // move.
  capnp::MallocMessageBuilder builder;
  auto results = builder.initRoot<::TestService::AttachResults>();
  results.setSize(0x1000);

  desktop::Handle carried[4] = {};
  size_t carriedCount = 0;
  TestService::AttachResultsHandles outgoing;
  outgoing.pages = desktop::base::Pageset(pageset);
  outgoing.put(results, carried, carriedCount);

  auto flat = capnp::messageToFlatArray(builder);
  auto payloadSize = flat.size() * sizeof(capnp::word);

  // 8-byte aligned, so the payload after the header is word-aligned, as capnp requires of anything
  // it reads; the buffer's alignment is the only way to guarantee it.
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
  if (written == desktop::SystemCallError::kSuccess) {
    outgoing.release();
  }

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

  // The payload starts where the header ends, word-aligned because the buffer is.
  capnp::FlatArrayMessageReader reader(
      kj::arrayPtr(reinterpret_cast<const capnp::word *>(received + sizeof(header)),
                   (receivedSize - sizeof(header)) / sizeof(capnp::word)));
  auto body = reader.getRoot<::TestService::AttachResults>();

  // take reads the marker, takes the handle the channel delivered, and checks it is a pageset
  // rather than whatever the peer happened to send.
  TestService::AttachResultsHandles incoming;
  auto handles = incoming.take(body, delivered, receivedHandles);

  debugf("  its payload reads size %llu, and its handle came back %s as %llu.\n",
         static_cast<unsigned long long>(body.getSize()),
         handles == HandleError::kValid ? "checked" : "refused",
         static_cast<unsigned long long>(static_cast<uint64_t>(incoming.pages.handle())));

  debugf("  allocating through the pageset that arrived: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(incoming.pages.handle(), 0, 0x1000)));

  // A handle of the wrong kind, as a peer using a different build of the interface would send. The
  // marker says a handle is present and one is, so only the kind check catches it.
  desktop::HandleInfo mistyped[1] = {};
  mistyped[0].handle = delivered[0].handle;
  mistyped[0].type = desktop::ObjectType::kChannel;
  mistyped[0].rights = delivered[0].rights;

  TestService::AttachResultsHandles refused;
  debugf("  a handle naming the wrong kind is %d, and one nobody claimed is %d.\n",
         static_cast<int>(refused.take(body, mistyped, 1)),
         static_cast<int>(refused.take(body, delivered, 2)));

  // What a receiver rejects before trusting any of the above. A peer can send each of these, so
  // each must produce an error rather than a crash.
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
         static_cast<long>(desktop::base::handleClose(incoming.pages.release())),
         static_cast<long>(desktop::base::handleClose(client)),
         static_cast<long>(desktop::base::handleClose(server)));

  return 0;
}

// The service half of the RPC test.
//
// One override per implemented method. forget is deliberately not overridden, so an unimplemented
// method gets the generated default.
//
// A handler owns its call and may wait without stopping the loop that read it. Both of these answer
// immediately, so the coroutine runs to completion on the loop's stack.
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

    // Two pages, so the caller can allocate the second after the reply is gone, showing the handle
    // it received is still its own.
    desktop::PagesetHandle pageset;
    if (auto error = desktop::base::pagesetCreate(0x2000, 0, &pageset);
        error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    context.results().setSize(size);

    // The pageset is named here rather than written into the payload; sending turns it into a
    // marker plus a handle in the channel's array.
    context.handles.pages = desktop::base::Pageset(pageset);

    context.reply();
    co_return;
  }
};

// The caller half, on the same executor as the service, so one thread does both.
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
      // ok() already means the handle arrived and is a pageset, so there is nothing more to check.
      debugf("  attach answered size %llu, and allocating through its handle: %ld.\n",
             static_cast<unsigned long long>(response.results().getSize()),
             static_cast<long>(
                 desktop::base::pagesetAlloc(response.handles.pages.handle(), 0, 0x1000)));

      kept = response.handles.pages.release();
    }
  }

  // A handle taken from a reply must outlive the reply: its holder owns it now.
  debugf("  the pageset still allocates once the reply has gone: %ld.\n",
         static_cast<long>(desktop::base::pagesetAlloc(kept, 0x1000, 0x1000)));

  desktop::base::handleClose(kept);

  // A method the service does not implement. The generated default answers without the service
  // author writing anything, and the error cannot be expressed as forget's declared results, so it
  // arrives as a status.
  {
    auto request = testService.forgetRequest();

    auto response = co_await request.send();
    debugf("  a method the service does not implement answered %ld.\n",
           static_cast<long>(response.status()));
  }

  executor.stop();
}

// A caller Client cannot act as: one sending a payload no encoder would produce.
//
// Raw rather than through Client, since Client encodes with capnp and this tests bytes that never
// came from capnp. The handler builds a reader over them, which throws, and Handled turns the
// exception into an error reply. A service that malformed input could stop would be broken, and
// this tests that it is not.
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

  // Exercise both decoding boundaries: a truncated segment and an out-of-bounds root pointer. The
  // root declares one pointer field so decoding must validate a nonempty object.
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
// reply, a call whose reply carries a handle, and the two failures a caller can cause.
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
  desktop::rpc::TestService::Server server(executor, desktop::base::Channel(serverEnd), service);

  desktop::base::rpc::Client transport(executor, desktop::base::Channel(clientEnd),
                                       desktop::rpc::TestService::kInterfaceId);
  desktop::rpc::TestService::Client testService(transport);

  server.start();
  transport.start();
  executor.spawn(testServiceClient(executor, testService, failures));

  executor.run();

  return failures;
}

// The same service sent a request no encoder would produce.
//
// Its own executor and channel rather than reusing those above: a Server's loop is a detached
// coroutine holding a reference to it, so the two could only share an executor if they also shared
// a lifetime. Only the probe reads the caller's end.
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
  desktop::rpc::TestService::Server server(executor, desktop::base::Channel(serverEnd), service);

  server.start();
  executor.spawn(rpcNonsense(executor, clientEnd, failures));

  executor.run();

  desktop::base::handleClose(clientEnd);

  return failures;
}

// Opens a name on this process's service registry and returns the channel.
//
// Its own executor and transport, like the RPC tests above, for the same reason: a Client's reader
// is a detached coroutine holding a reference to it, so the two must be torn down together. That
// makes this one conversation, which is what a registry request is.
static desktop::base::Task openClient(desktop::base::Executor &executor,
                                      desktop::rpc::ServiceRegistry::Client &serviceRegistry,
                                      const char *name, desktop::base::Channel &channel,
                                      desktop::SystemCallError &status) {
  auto request = serviceRegistry.openRequest();
  request.setName(name);

  auto response = co_await request.send();
  status = response.status();

  if (response.ok()) {
    // ok() already means a handle arrived and is a channel. It outlives the reply, so it is taken
    // out of the response.
    channel = response.handles.service.take();
  }

  executor.stop();
}

static desktop::SystemCallError openService(const char *name, desktop::base::Channel &channel) {
  auto registry = desktop::base::connectRegistry();
  if (!registry.valid()) {
    debugf("This process was created holding no channel, so there is nothing to ask.\n");
    return desktop::SystemCallError::kNotFound;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return desktop::SystemCallError::kNoMemory;
  }

  auto status = desktop::SystemCallError::kSuccess;
  desktop::base::rpc::Client transport(executor, std::move(registry),
                                       desktop::rpc::ServiceRegistry::kInterfaceId);
  desktop::rpc::ServiceRegistry::Client serviceRegistry(transport);

  transport.start();
  executor.spawn(openClient(executor, serviceRegistry, name, channel, status));
  executor.run();

  return status;
}

// Asks the Loader to start a program, over the channel this process was created with.
//
// This is a call to another program rather than the kernel, and it returns a process built by the
// Loader in user space on request.
//
// Twice, since the second launch shows the Loader reclaims finished processes: a session is
// collected at the launch after it ended, so a Loader that never reclaimed anything would look the
// same until a second launch.
static desktop::base::Task loaderClient(desktop::base::Executor &executor,
                                        desktop::rpc::Loader::Client &loader, int &failures) {
  // Hello's own exit code, so reading it back shows the process that ran is the one requested, not
  // just one that ended.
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

    // ok() already means a handle arrived and is a process. It outlives the reply, so it is taken
    // out of the response.
    auto started = response.handles.process.release();
    debugf("  turn %d: the Loader started Hello, answering with process handle %llu.\n", turn,
           static_cast<unsigned long long>(static_cast<uint64_t>(started)));

    // Waited for here rather than after the executor stops: a process handle becomes signaled, and
    // this is how waiting on one looks inside an executor.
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

  // A name the archive does not contain. The Loader must answer rather than stop, since a caller
  // could otherwise end the service by asking for the wrong thing.
  auto missing = loader.launchRequest();
  missing.setName("NotInTheArchive");

  auto refused = co_await missing.send();
  debugf("  asking for a program that is not there answered %ld.\n",
         static_cast<long>(refused.status()));

  if (refused.ok()) {
    debugf("  it should not have succeeded.\n");
    ++failures;
  }

  // A bare name is an archive application and a path is in the namespace, which is how programs on
  // a volume are requested; useNamespace tests that once the namespace is assembled. This is the
  // same call finding nothing, which must still be answered.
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

// Exercises the Loader's own interface, which this process reaches through the service registry it
// was created with, where the Loader is one of the services available.
static int useLoader() {
  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("Opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  debugf("Asking the Loader for another program, on channel %llu:\n",
         static_cast<unsigned long long>(static_cast<uint64_t>(channel.handle())));

  desktop::base::Executor executor;
  if (!executor.valid()) {
    debugf("The loader exercise could not create an executor.\n");
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);

  transport.start();
  executor.spawn(loaderClient(executor, loader, failures));
  executor.run();

  transport.close();
  return failures;
}

// A Stream this program serves itself, so a launched program's output comes back here instead of to
// the screen.
//
// That is all redirection is. There is no mode or path, and the child knows nothing: the Loader put
// a channel in its table when building it, the C library found it in the auxiliary vector, and
// descriptor one is that channel. This class is on the other end.
class CapturedStream : public desktop::rpc::Stream::Service {
public:
  desktop::base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    captured_.append(reinterpret_cast<const char *>(data.begin()), data.size());

    context.results().setWritten(data.size());
    context.reply();
    co_return;
  }

  // No event: always ready.
  desktop::base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.reply();
    co_return;
  }

  const std::string &captured() const { return captured_; }

private:
  std::string captured_;
};

// The other direction: bytes a child reads. Once the fixture is consumed this returns an empty
// result, which is end of file.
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

  // No event: always ready.
  desktop::base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.reply();
    co_return;
  }

private:
  std::string contents_;
  size_t position_ = 0;
};

// Launches a program with streams this program serves, waits for it, and reads back its output and
// exit code. A null error stream leaves the child's errors on the terminal.
static desktop::base::Task
redirectedLauncher(desktop::base::Executor &executor, desktop::rpc::Loader::Client &loader,
                   const char *name, desktop::ChannelHandle stream, desktop::ChannelHandle errors,
                   long &code, int &failures, std::vector<std::string> arguments = {}) {
  auto request = loader.launchRequest();
  request.setName(name);

  // The program's name first, as argv[0].
  if (!arguments.empty()) {
    auto list = request.initArguments(static_cast<unsigned>(arguments.size() + 1));
    list.set(0, name);
    for (size_t at = 0; at < arguments.size(); ++at) {
      list.set(static_cast<unsigned>(at + 1), arguments[at]);
    }
  }

  // Moved, not shared: the far end goes into the child's table as the process is created, and this
  // end is served above.
  request.handles.standardOut = desktop::base::Channel(stream);
  if (errors.isValid()) {
    request.handles.standardError = desktop::base::Channel(errors);
  }

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching %s with a stream of our own failed with %ld.\n", name,
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();

  // Waiting makes the capture complete: everything it printed was written before it exited, and
  // each reply this program sent acknowledged a write that had already arrived.
  auto ended = co_await desktop::base::Awaitable(executor, child.handle());
  if (ended != desktop::SystemCallError::kSuccess) {
    debugf("  waiting for the redirected %s failed with %ld.\n", name, static_cast<long>(ended));
    ++failures;
  } else {
    desktop::base::processGetExitCode(child.handle(), &code);
  }

  executor.stop();
}

// Asking the Loader to end every app, which this program may not do.
//
// The restriction is the point. Only a program whose manifest declares `loader:end` may ask, and
// the Loader takes the caller's manifest from the session the connection was opened from, not from
// the message, so nothing this program could send would pass. The Power service exercises the
// permitted path; see services/power.md.
static desktop::base::Task endProgramsCaller(desktop::base::Executor &executor,
                                             desktop::rpc::Loader::Client &loader, int &failures) {
  auto request = loader.endProgramsRequest();
  request.setScope(::ProgramScope::APPS);
  request.setGraceMilliseconds(0);

  auto answer = co_await request.send();
  debugf("  asking to end every app: %ld.\n",
         static_cast<long>(answer.ok() ? desktop::SystemCallError::kSuccess : answer.status()));

  if (answer.ok() || (answer.status() != desktop::SystemCallError::kAccessDenied)) {
    debugf("  a program that does not declare loader:end was not refused.\n");
    ++failures;
  }

  executor.stop();
}

static int refusesToEndPrograms() {
  debugf("Asking the Loader to stop every program:\n");

  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  executor.spawn(endProgramsCaller(executor, loader, failures));
  executor.run();

  transport.close();
  return failures;
}

// The value of one boot command line option, or `fallback` when it is absent. tools/run.py sets
// power= and graphics= on every run to tell the suite what the run expects.
static std::string bootOption(const char *name, const char *fallback) {
  return desktop::base::commandLineOption(name).value_or(fallback);
}

// Whether measure= on the boot command line names this benchmark among its comma-separated ones.
static bool measuring(std::string_view benchmark) {
  auto names = bootOption("measure", "");
  for (size_t start = 0; start <= names.size();) {
    auto end = names.find(',', start);
    end = (end == std::string::npos) ? names.size() : end;
    if (std::string_view(names).substr(start, end - start) == benchmark) {
      return true;
    }
    start = end + 1;
  }
  return false;
}

// Exercises redirection: a program's output going where its parent chose rather than to the
// terminal.
static int useRedirection() {
  debugf("Launching Hello with its output pointed back at this program:\n");

  desktop::base::Channel channel;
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
  desktop::rpc::Stream::Server server(executor, std::move(pair.first), captured);
  server.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  long code = -1;
  executor.spawn(redirectedLauncher(executor, loader, "Hello", pair.second.release(),
                                    desktop::ChannelHandle{}, code, failures));
  executor.run();

  transport.close();

  // Its output, which never reached the screen. Hello prints three lines and names itself in the
  // first, identifying the output as the child's.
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

  // Printed again, to the terminal, since this program was given no stream, so the two ends of the
  // test go visibly different places.
  size_t start = 0;
  while (start < text.size()) {
    auto end = text.find('\n', start);
    end = (end == std::string::npos) ? text.size() : end;
    debugf("    | %.*s\n", static_cast<int>(end - start), text.data() + start);
    start = end + 1;
  }

  return failures;
}

// The utility reads the ring through Logger and writes its bytes to the stream supplied by its
// caller. A direct debug-port line is included even when the Logger's level drops info messages.
static int useLogview() {
  constexpr char marker[] = "Logview delivery check.\n";
  size_t written = 0;
  if (desktop::base::debugWrite(marker, sizeof(marker) - 1, &written) !=
          desktop::SystemCallError::kSuccess ||
      written != sizeof(marker) - 1) {
    debugf("  writing the logview marker failed.\n");
    return 1;
  }

  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening loader for logview failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  auto pair = desktop::base::Channel::create();
  CapturedStream captured;
  desktop::rpc::Stream::Server server(executor, std::move(pair.first), captured);
  server.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  long code = -1;
  int failures = 0;
  executor.spawn(redirectedLauncher(executor, loader, "logview", pair.second.release(),
                                    desktop::ChannelHandle{}, code, failures));
  executor.run();
  transport.close();

  if (code != 0) {
    debugf("  logview exited with %ld.\n", code);
    ++failures;
  }
  if (captured.captured().find(marker) == std::string::npos) {
    debugf("  logview output did not contain the log marker.\n");
    ++failures;
  }
  return failures;
}

// Runs loglevel with these arguments, and returns what it printed.
static std::string runLoglevel(std::vector<std::string> arguments, int &failures) {
  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  Opening the loader for loglevel failed with %ld.\n", static_cast<long>(status));
    ++failures;
    return {};
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    ++failures;
    return {};
  }

  auto pair = desktop::base::Channel::create();
  CapturedStream captured;
  desktop::rpc::Stream::Server server(executor, std::move(pair.first), captured);
  server.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  long code = -1;
  executor.spawn(redirectedLauncher(executor, loader, "loglevel", pair.second.release(),
                                    desktop::ChannelHandle{}, code, failures,
                                    std::move(arguments)));
  executor.run();
  transport.close();

  if (code != 0) {
    debugf("  loglevel exited with %ld.\n", code);
    ++failures;
  }

  return captured.captured();
}

// The level loglevel listed for a name, or empty if it listed none.
static std::string listedLevel(const std::string &listing, const std::string &name) {
  for (size_t line = 0; line < listing.size();) {
    auto end = listing.find('\n', line);
    end = (end == std::string::npos) ? listing.size() : end;
    auto text = listing.substr(line, end - line);
    if (text.starts_with(name + " ")) {
      return text.substr(text.find_last_of(' ') + 1);
    }

    line = end + 1;
  }

  return {};
}

// Changes this program's level with loglevel, a separate program, and lists it. The change must
// reach this program's own check, as changeLogLevels shows for a change it makes itself.
static int useLoglevel() {
  const auto *tag = desktop::base::logTag();
  if (!tag) {
    return 1;
  }

  int failures = 0;

  // What this run configured, so it can be put back.
  auto before = runLoglevel({}, failures);
  auto original = listedLevel(before, tag);
  if (listedLevel(before, "(default)").empty()) {
    debugf("  loglevel did not list the default level:\n%s", before.c_str());
    ++failures;
  }

  runLoglevel({std::string(tag) + "=trace"}, failures);
  if (!desktop::base::logEnabled(desktop::base::LogLevel::kTrace)) {
    debugf("  Trace was still dropped after loglevel lowered this program's level to it.\n");
    ++failures;
  }

  auto listed = runLoglevel({}, failures);
  if (listedLevel(listed, tag) != "trace") {
    debugf("  loglevel did not list the level it set:\n%s", listed.c_str());
    ++failures;
  }

  runLoglevel({std::string(tag) + "=" + (original.empty() ? std::string("default") : original)},
              failures);
  auto after = runLoglevel({}, failures);
  auto restored = original.empty() ? listedLevel(after, "(default)") : original;
  if (listedLevel(after, tag) != original) {
    debugf("  loglevel did not put this program's level back:\n%s", after.c_str());
    ++failures;
  }

  if (desktop::base::logEnabled(desktop::base::LogLevel::kTrace) != (restored == "trace")) {
    debugf("  After loglevel put this program's level back, trace was %s.\n",
           desktop::base::logEnabled(desktop::base::LogLevel::kTrace) ? "kept" : "dropped");
    ++failures;
  }

  return failures;
}

// Loads the library each Vulkan driver manifest names, as the Vulkan loader does. A machine without
// a driver's GPU never needs its library, so vkinfo reporting no device says nothing about whether
// the library can be loaded at all; this does.
static int loadVulkanDrivers() {
  constexpr const char *kManifests = "/Desktop/Libraries/vulkan/icd.d";
  auto *directory = opendir(kManifests);
  if (!directory) {
    debugf("  %s cannot be opened.\n", kManifests);
    return 1;
  }

  int failures = 0;
  int drivers = 0;
  while (auto *entry = readdir(directory)) {
    std::string name = entry->d_name;
    if ((name.size() < 5) || (name.compare(name.size() - 5, 5, ".json") != 0)) {
      continue;
    }
    ++drivers;
    std::ifstream file(std::string(kManifests) + "/" + name);
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    auto key = text.find("\"library_path\"");
    auto open = (key == std::string::npos) ? key : text.find('"', text.find(':', key));
    auto close = (open == std::string::npos) ? open : text.find('"', open + 1);
    if (close == std::string::npos) {
      debugf("  %s names no library.\n", name.c_str());
      ++failures;
      continue;
    }
    auto library = text.substr(open + 1, close - open - 1);
    auto *handle = dlopen(library.c_str(), RTLD_NOW);
    if (!handle) {
      debugf("  %s: %s cannot be loaded: %s\n", name.c_str(), library.c_str(), dlerror());
      ++failures;
      continue;
    }
    if (!dlsym(handle, "vk_icdGetInstanceProcAddr")) {
      debugf("  %s: %s has no vk_icdGetInstanceProcAddr.\n", name.c_str(), library.c_str());
      ++failures;
    } else {
      debugf("  %s loads %s.\n", name.c_str(), library.c_str());
    }
    dlclose(handle);
  }
  closedir(directory);
  if (!drivers) {
    debugf("  %s holds no driver manifest.\n", kManifests);
    ++failures;
  }
  return failures;
}

// Whether the machine has a Vulkan device: a Venus one when run with graphics=vulkan, or an AMD GPU
// that RADV reaches through the native-context protocol.
static bool hasVulkanDevice() {
  if (bootOption("graphics", "auto") == "vulkan") {
    return true;
  }
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  desktop_gpu_close(gpu);
  return gpu != nullptr;
}

// Runs vkinfo, which creates a Vulkan device and waits for one empty submission.
//
// On a machine with a Vulkan device the submission must complete. On any other, vkinfo must still
// start, load the loader and ICDs, and say there is no device rather than crash. See
// drivers/gpu.md.
static int useVulkan() {
  debugf("Loading the Vulkan drivers:\n");
  if (auto failures = loadVulkanDrivers()) {
    return failures;
  }

  auto accelerated = hasVulkanDevice();
  debugf("Running vkinfo, %s:\n",
         accelerated ? "expecting a Vulkan device" : "expecting no Vulkan device");

  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  auto output = desktop::base::Channel::create();
  auto errors = desktop::base::Channel::create();

  CapturedStream captured;
  desktop::rpc::Stream::Server outputServer(executor, std::move(output.first), captured);
  desktop::rpc::Stream::Server errorServer(executor, std::move(errors.first), captured);
  outputServer.start();
  errorServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  long code = -1;
  executor.spawn(redirectedLauncher(executor, loader, "vkinfo", output.second.release(),
                                    errors.second.release(), code, failures));
  executor.run();

  transport.close();

  // 0 is a completed submission, 2 is no device, and anything else is a failure.
  constexpr long kNoDevice = 2;
  auto expected = accelerated ? 0 : kNoDevice;
  failures += code != expected;

  // A driver says why it failed on vkinfo's error stream, so a failure shows that output at a level
  // the kept log of a production boot keeps.
  const auto &text = captured.captured();
  size_t start = 0;
  while (start < text.size()) {
    auto end = text.find('\n', start);
    end = (end == std::string::npos) ? text.size() : end;
    if (failures) {
      desktop::base::logError("vkinfo | %.*s", static_cast<int>(end - start), text.data() + start);
    } else {
      debugf("    | %.*s\n", static_cast<int>(end - start), text.data() + start);
    }
    start = end + 1;
  }
  if (failures) {
    desktop::base::logError("vkinfo exited with %ld, expecting %ld.", code, expected);
  } else {
    debugf("  vkinfo exited with %ld, expecting %ld.\n", code, expected);
  }
  return failures;
}

// Runs a program from the volume with its output captured, and checks it exits with `expected`.
// What it printed is logged either way, as errors when it failed, so a headless console says why.
static int runProgram(const char *program, long expected) {
  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  auto output = desktop::base::Channel::create();
  auto errors = desktop::base::Channel::create();
  CapturedStream captured;
  desktop::rpc::Stream::Server outputServer(executor, std::move(output.first), captured);
  desktop::rpc::Stream::Server errorServer(executor, std::move(errors.first), captured);
  outputServer.start();
  errorServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  long code = -1;
  executor.spawn(redirectedLauncher(executor, loader, program, output.second.release(),
                                    errors.second.release(), code, failures));
  executor.run();
  transport.close();

  failures += code != expected;

  const auto &text = captured.captured();
  size_t start = 0;
  while (start < text.size()) {
    auto end = text.find('\n', start);
    end = (end == std::string::npos) ? text.size() : end;
    if (failures) {
      desktop::base::logError("%s | %.*s", program, static_cast<int>(end - start),
                              text.data() + start);
    } else {
      desktop::base::logInfo("%s | %.*s", program, static_cast<int>(end - start),
                             text.data() + start);
    }
    start = end + 1;
  }
  if (failures) {
    desktop::base::logError("%s exited with %ld, expecting %ld.", program, code, expected);
  }
  return failures;
}

// Runs a program that takes the screen through VK_KHR_display and presents frames.
//
// Where the AMD GPU drives the display every frame must be presented, and the program exits 0;
// anywhere else it must say there is no display to present to, and exit 2. Its output is a few
// lines, logged either way, so the kept log of a hardware run records the frame timing. See
// ports/mesa/README.md, Presenting.
static int runPresenter(const char *program) {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  auto presents = gpu != nullptr;
  desktop_gpu_close(gpu);

  constexpr long kNoDisplay = 2;
  return runProgram(program, presents ? 0 : kNoDisplay);
}

// vkpresent: 120 swapchain images cleared to a new color each, through Mesa's WSI alone.
static int useVulkanPresentation() { return runPresenter("vkpresent"); }

// graphitepresent: compositor-shaped frames drawn with Skia Graphite through
// drawing::VulkanDisplay.
static int useGraphitePresentation() { return runPresenter("graphitepresent"); }

// vkwindow: 240 swapchain images cleared to a new color each, presented into a window through
// VK_DESKTOP_window_surface, which the compositor samples where it composes on the AMD GPU. It
// exits 2 where Vulkan cannot present into windows, as runPresenter's programs do where there is no
// display. See services/windows.md, Buffers drawn on a GPU.
static int useVulkanWindow() { return runPresenter("vkwindow"); }

// Both ends of the child's streams, closed from their own task rather than inside the handler
// requesting it, since the read that requested it is still unwinding there.
struct StreamHangup {
  desktop::rpc::Stream::Server *input = nullptr;
  desktop::rpc::Stream::Server *output = nullptr;
};

static desktop::base::Task hangUpStreams(StreamHangup &ends) {
  ends.input->close();
  ends.output->close();
  co_return;
}

// What a program sees when the far end of its streams goes away, as when a terminal window is
// closed.
//
// Reads are held rather than answered, so the child is waiting on one when the hangup happens. That
// first read triggers the hangup: the parent has no other way to know the child got that far, and a
// delay instead would make this racy.
class HangingStream : public desktop::rpc::Stream::Service {
public:
  HangingStream(desktop::base::Executor &executor, StreamHangup &ends)
      : executor_(executor), ends_(ends) {}

  desktop::base::rpc::Handled read(ReadContext context) override {
    // The context owns the call's reply target, so keeping it keeps the read pending.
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

  // Never readable, since reads are held.
  desktop::base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.handles.event = desktop::base::Event(readiness_.subscribe());
    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  StreamHangup &ends_;
  desktop::base::ReadinessPublisher readiness_{desktop::base::kReadinessWritable};
  std::vector<ReadContext> held_;
};

// Run by the window tests (apps/testsuite/window.cpp) as `Terminal TestSuite --terminal`, so its
// standard streams are a Terminal's: what the C library reports about a real terminal. Failures go
// to the log; the count is the exit status, which Terminal passes on.
static int terminalChild() {
  int failures = 0;
  struct termios attributes = {};
  struct winsize window = {};
  if (tcgetattr(STDIN_FILENO, &attributes) || !(attributes.c_lflag & ICANON) ||
      ioctl(STDIN_FILENO, TIOCGWINSZ, &window) || !window.ws_col || !window.ws_row) {
    desktop::base::logError("The canonical terminal description is unavailable (errno %d).", errno);
    ++failures;
  }
  // getpass() drains the terminal before its prompt.
  if (tcdrain(STDIN_FILENO)) {
    desktop::base::logError("tcdrain on the terminal failed with errno %d.", errno);
    ++failures;
  }
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || !isatty(STDERR_FILENO)) {
    desktop::base::logError("A Terminal's streams are not all terminals.");
    ++failures;
  }
  return failures;
}

// The hangup test's child. Everything it checks happens after its streams are gone, so it reports
// failures to the log, a separate channel still open, and returns the count as its exit status.
static int hungUpStreamsChild() {
  int failures = 0;

  // Waiting here when the far end closes, the most important case: a read already pending when a
  // terminal window is closed. No bytes and no error means end of input.
  char byte = 0;
  auto pending = read(STDIN_FILENO, &byte, 1);
  if (pending != 0) {
    desktop::base::logError("A read pending when the stream went answered %ld, errno %d.",
                            static_cast<long>(pending), errno);
    ++failures;
  }

  // The other case: a read started after the far end has gone rather than already waiting. The two
  // fail differently internally and must report the same.
  auto again = read(STDIN_FILENO, &byte, 1);
  if (again != 0) {
    desktop::base::logError("A read of a stream that had gone answered %ld, errno %d.",
                            static_cast<long>(again), errno);
    ++failures;
  }

  // Ready rather than an error, so a program polling around a delay still has a delay to wait out.
  pollfd waiting = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
  auto ready = poll(&waiting, 1, 0);
  if ((ready != 1) || !(waiting.revents & POLLIN)) {
    desktop::base::logError("Polling a stream that had gone answered %d with revents %d, errno %d.",
                            ready, waiting.revents, errno);
    ++failures;
  }

  // The writer is told, rather than having its output diverted to the debug port for the rest of
  // its run.
  auto written = write(STDOUT_FILENO, "gone", 4);
  if ((written != -1) || (errno != EIO)) {
    desktop::base::logError("Writing to a stream that had gone answered %ld, errno %d.",
                            static_cast<long>(written), errno);
    ++failures;
  }

  return failures;
}

// The nonblocking stream test's child, given a scripted terminal holding "ab": with O_NONBLOCK set,
// standard input reads what is buffered and then fails with EAGAIN rather than waiting. Returns the
// number of failures as its exit status, reporting them to the log.
static int nonblockingStreamChild() {
  int failures = 0;
  auto flags = fcntl(STDIN_FILENO, F_GETFL);
  if ((flags == -1) || (flags & O_NONBLOCK) || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) ||
      !(fcntl(STDIN_FILENO, F_GETFL) & O_NONBLOCK)) {
    desktop::base::logError("O_NONBLOCK could not be set on a stream (errno %d).", errno);
    return 1;
  }

  std::string received;
  char bytes[2];
  while (received.size() < 2) {
    auto count = read(STDIN_FILENO, bytes, sizeof(bytes));
    if (count <= 0) {
      desktop::base::logError("A nonblocking read of buffered input answered %ld, errno %d.",
                              static_cast<long>(count), errno);
      return failures + 1;
    }
    received.append(bytes, static_cast<size_t>(count));
  }
  if (received != "ab") {
    desktop::base::logError("A nonblocking stream read \"%s\".", received.c_str());
    ++failures;
  }

  auto empty = read(STDIN_FILENO, bytes, 1);
  if ((empty != -1) || (errno != EAGAIN)) {
    desktop::base::logError("A nonblocking read with nothing buffered answered %ld, errno %d.",
                            static_cast<long>(empty), errno);
    ++failures;
  }

  if (fcntl(STDIN_FILENO, F_SETFL, flags) || (fcntl(STDIN_FILENO, F_GETFL) & O_NONBLOCK)) {
    desktop::base::logError("O_NONBLOCK could not be cleared on a stream.");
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
  request.handles.standardIn = desktop::base::Channel(input);
  request.handles.standardOut = desktop::base::Channel(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    desktop::base::logError("Launching the hangup child failed with %ld.",
                            static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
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

// A program whose terminal disappears while in use, as closing a terminal window does to everything
// connected to that Terminal. See services/output.md.
static int useStreamHangup() {
  debugf("Taking a child's streams away while it is using them:\n");

  desktop::base::Channel channel;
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
  desktop::rpc::Stream::Server inputServer(executor, std::move(input.first), serving);
  desktop::rpc::Stream::Server outputServer(executor, std::move(output.first), serving);
  ends.input = &inputServer;
  ends.output = &outputServer;
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  executor.spawn(hungUpStreamsLauncher(executor, loader, input.second.release(),
                                       output.second.release(), failures));
  executor.run();

  transport.close();
  return failures;
}

// Holds every read until a write of "release" answers them, and reports how many it holds as the
// window width, which the child can ask while one of its threads waits on a read.
class HeldReadStream : public desktop::rpc::Stream::Service {
public:
  desktop::base::rpc::Handled read(ReadContext context) override {
    held_.push_back(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    std::string_view text(reinterpret_cast<const char *>(data.begin()), data.size());
    context.results().setWritten(static_cast<uint32_t>(data.size()));
    context.reply();

    if (text == "release") {
      auto waiting = std::move(held_);
      held_.clear();
      for (auto &held : waiting) {
        held.results().initData(1)[0] = 'r';
        held.results().setEvent(::ReadEvent::NONE);
        held.reply();
      }
    }
    co_return;
  }

  desktop::base::rpc::Handled windowSize(WindowSizeContext context) override {
    context.results().setColumns(static_cast<uint16_t>(held_.size()));
    context.results().setRows(1);
    context.reply();
    co_return;
  }

private:
  std::vector<ReadContext> held_;
};

// The held-read test's child. One thread reads standard input, which the parent holds unanswered,
// while this one makes descriptor calls that must not wait for it. A regression would block them
// until the read is answered, which only this thread can ask for, so a watchdog ends the process
// rather than letting the suite hang.
static int heldStreamReadChild() {
  int failures = 0;

  std::mutex lock;
  std::condition_variable changed;
  bool checked = false;
  std::thread watchdog([&] {
    std::unique_lock held(lock);
    if (!changed.wait_for(held, std::chrono::seconds(10), [&] { return checked; })) {
      desktop::base::logError("Descriptor calls waited for another thread's pending stream read.");
      _exit(1);
    }
  });

  char byte = 0;
  std::atomic<long> got{-2};
  std::thread reader([&] { got.store(read(STDIN_FILENO, &byte, 1)); });

  // Until the service holds the read, so the calls below overlap it.
  const auto *files = desktop::base::fileOperations();
  for (;;) {
    uint16_t columns = 0;
    uint16_t rows = 0;
    if (auto error = files->windowSize(STDOUT_FILENO, &columns, &rows)) {
      desktop::base::logError("Asking for the window size failed with %d.", error);
      ++failures;
      break;
    }
    if (columns) {
      break;
    }
    sched_yield();
  }

  // A message to the namespace, a message on the stream being read, and a table change.
  struct stat about = {};
  if (stat("/", &about)) {
    desktop::base::logError("stat(\"/\") during a pending read failed with errno %d.", errno);
    ++failures;
  }
  if (write(STDOUT_FILENO, "probe", 5) != 5) {
    desktop::base::logError("Writing during a pending read failed with errno %d.", errno);
    ++failures;
  }
  auto copy = dup(STDOUT_FILENO);
  if ((copy < 0) || close(copy)) {
    desktop::base::logError("Duplicating during a pending read failed with errno %d.", errno);
    ++failures;
  }
  if (got.load() != -2) {
    desktop::base::logError("The held read returned %ld before it was answered.", got.load());
    ++failures;
  }

  {
    std::lock_guard held(lock);
    checked = true;
  }
  changed.notify_one();
  watchdog.join();

  if (write(STDOUT_FILENO, "release", 7) != 7) {
    desktop::base::logError("Writing the release failed with errno %d.", errno);
    ++failures;
  }
  reader.join();
  if ((got.load() != 1) || (byte != 'r')) {
    desktop::base::logError("The released read returned %ld with '%c'.", got.load(), byte);
    ++failures;
  }

  return failures;
}

static desktop::base::Task heldStreamReadLauncher(desktop::base::Executor &executor,
                                                  desktop::rpc::Loader::Client &loader,
                                                  desktop::ChannelHandle input,
                                                  desktop::ChannelHandle output, int &failures) {
  auto request = loader.launchRequest();
  request.setName("TestSuite");
  auto arguments = request.initArguments(2);
  arguments.set(0, "TestSuite");
  arguments.set(1, "--held-stream-read");
  request.handles.standardIn = desktop::base::Channel(input);
  request.handles.standardOut = desktop::base::Channel(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    desktop::base::logError("Launching the held-read child failed with %ld.",
                            static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
  if (auto status = co_await desktop::base::Awaitable(executor, child.handle());
      status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Waiting for the held-read child failed with %ld.",
                            static_cast<long>(status));
    ++failures;
    executor.stop();
    co_return;
  }

  long code = -1;
  child.tryExitCode(&code);
  if (code) {
    desktop::base::logError("The held-read child failed %ld of its check(s).", code);
    failures += (code > 0) ? static_cast<int>(code) : 1;
  }

  executor.stop();
}

// A thread blocked reading a stream leaves the process's other descriptor calls free. See
// services/files.md.
static int useHeldStreamRead() {
  debugf("Making descriptor calls while another thread waits to read a stream:\n");

  desktop::base::Channel channel;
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

  HeldReadStream serving;
  desktop::rpc::Stream::Server inputServer(executor, std::move(input.first), serving);
  desktop::rpc::Stream::Server outputServer(executor, std::move(output.first), serving);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  executor.spawn(heldStreamReadLauncher(executor, loader, input.second.release(),
                                        output.second.release(), failures));
  executor.run();

  transport.stop();
  inputServer.stop();
  outputServer.stop();
  executor.drain();
  transport.close();
  return failures;
}

// Runs the zsh port as a real child, including one command that starts a second child. A
// language-level check rather than a version check: it shows the shell can parse and run useful
// input with DesktopOS's process and file support.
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
      3, // Where the shell thinks it started. zsh determines this by comparing stat(".")
         // with stat($HOME) and then stat($PWD), so this checks that two different
         // directories have different inode numbers; with st_ino zero everywhere, zsh
         // would conclude it was in $HOME.
      "print -- start:$PWD; "
      "print -- builtin:$DESKTOP_ZSH_TEST; "
      "shell_function() { print -- function:$1; }; shell_function works; "
      "cd /Desktop/Apps || exit 10; print -- cwd:$PWD; "
      "print -- /Desktop/Apps/H*; "
      "Hello; print -- external:$?; "
      // Checks path handling: relative paths use the inherited PWD, and PATH lookup finds the
      // installed toybox links.
      "cd /Desktop/Settings/System || exit 11; wc -c Log.schema.json; "
      "basename /one/two/three; "
      // Every pipeline stage is a separately launched program. Absolute names are used where zsh
      // has a builtin of the same name, since a builtin cannot run concurrently with the Stream
      // relay without cloning the shell.
      "/Desktop/Apps/printf 'alpha\\nbeta\\n' | "
      "  /Desktop/Apps/sed 's/^/pipeline-basic:/'; "
      "/Desktop/Apps/cat | /Desktop/Apps/sed 's/^/pipeline-input:/'; "
      "/Desktop/Apps/printf 'three\\n' | /Desktop/Apps/tr a-z A-Z | "
      "  /Desktop/Apps/sed 's/^/pipeline-three:/'; "
      "value=expanded; /Desktop/Apps/printf 'pipeline-arg:%s\\n' \"$value\" | "
      "  /Desktop/Apps/cat; "
      "/Desktop/Apps/printf '%s\\n' /Desktop/Apps/H* | "
      "  /Desktop/Apps/sed 's#^#pipeline-glob:#'; "
      // More than the relay's 64 KB capacity, showing that writer and reader make progress
      // together rather than the shell buffering a command's entire output.
      "/Desktop/Apps/seq 1 20000 | /Desktop/Apps/wc -l | "
      "  /Desktop/Apps/sed 's/^/pipeline-large:/'; "
      // head closes its input while yes is still writing. The runner ends the producer with the
      // conventional SIGPIPE status, although the OS has no signals.
      "/Desktop/Apps/yes early | /Desktop/Apps/head -n 1 | "
      "  /Desktop/Apps/sed 's/^/pipeline-early:/'; "
      "print -- pipeline-early-status:${(j:,:)pipestatus}:$?; "
      // The diagnostic starts on stderr, and |& redirects it into sed's stdin.
      "/Desktop/Apps/ls /definitely-not-present |& "
      "  /Desktop/Apps/sed 's/^/pipeline-stderr:/'; "
      "/Desktop/Apps/false | /Desktop/Apps/true; "
      "print -- pipeline-status:${(j:,:)pipestatus}:$?; "
      "setopt pipefail; /Desktop/Apps/false | /Desktop/Apps/true; "
      "print -- pipeline-pipefail:${(j:,:)pipestatus}:$?; unsetopt pipefail; "
      "! /Desktop/Apps/true | /Desktop/Apps/false; "
      "print -- pipeline-not:${(j:,:)pipestatus}:$?; "
      // Rejected before wc launches: only external stages are supported.
      "print nope | /Desktop/Apps/wc -l; print -- pipeline-rejected:$?; "
      // Collection also resolves every executable before the first stage starts.
      "/Desktop/Apps/not-there | /Desktop/Apps/true; "
      "print -- pipeline-not-found:${(j:,:)pipestatus}:$?; "
      // Redirection. The shell applies it to its own descriptors, as upstream does, and the
      // launcher gives a child whatever descriptors 0, 1 and 2 have become, so builtins, compound
      // commands and external commands all redirect the same way. The test creates the directory
      // before the shell starts.
      "dir=\"$DESKTOP_TEST_DATA_ROOT/redirection\"; "
      "print -- one > $dir/out; print -- two >> $dir/out; "
      // Two reads under one redirection: a compound command run in this shell, so they share the
      // descriptor and the second continues where the first stopped.
      "{ read first; read second } < $dir/out; "
      "print -- redir-file:$first:$second; "
      // The line showing fixfds() restored descriptor 1. Everything after it in the capture shows
      // the same, but this line identifies it.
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
      // A closed descriptor. The child gets a stream that discards writes rather than one where
      // writes fail, unlike POSIX; see ports/zsh/README.md.
      "/Desktop/Apps/printf 'discarded\\n' >&-; print -- redir-closed:$?; "
      // MULTIOS is off, so the last redirection wins rather than a tee being forked.
      "print -- last > $dir/out > $dir/appended; "
      "read multios < $dir/appended; print -- redir-multios:$multios; "
      // Still rejected, before anything is opened: process substitution needs a second process
      // joined by a pipe, and a subshell is a clone of this one. Under eval, since the diagnostic
      // is an error, which would end a -c script; eval recovers so the rest can run.
      "eval '/Desktop/Apps/cat < <(/Desktop/Apps/true)'; "
      "print -- redir-substitution:$?; "
      "eval '( print -- sub ) > $dir/out'; print -- redir-subshell:$?; "
      // A here-string and a here-document, one path in zsh, implemented here as an in-memory
      // descriptor rather than a temporary file.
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
      // exec, which redirects this shell rather than one command, permanently. So the way back is
      // the usual one: save a copy of the descriptor first. A child launched in between gets the
      // file, since the launcher asks what descriptor 1 is now.
      "exec 3>&1; exec > $dir/session; "
      "print -- session-builtin; /Desktop/Apps/printf 'session-child\\n'; "
      "exec 1>&3 3>&-; "
      "{ read builtinLine; read childLine } < $dir/session; "
      "print -- redir-exec:$builtinLine:$childLine; "
      // This shell's output is a capture rather than a terminal, and reports so, as does a file,
      // the same question asked of a redirected descriptor.
      "[[ -t 1 ]] && print -- tty-shell:yes || print -- tty-shell:no; "
      "{ [[ -t 1 ]] && print -- yes || print -- no } > $dir/out; "
      "read watched < $dir/out; print -- tty-file:$watched; "
      "/Desktop/Apps/tty | /Desktop/Apps/sed 's/^/tty-piped:/'; "
      // A pipeline stage's own redirections, which the collector opens before launching any stage:
      // the shell has not become any of these processes, so it cannot use its own descriptors for
      // them.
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
      // Rejected: the pipe owns the end a middle stage would redirect, and nothing is opened or
      // launched for such a pipeline.
      "/Desktop/Apps/cat > $dir/session | /Desktop/Apps/wc -l; "
      "print -- stage-rejected:$?; "
      // Characters rather than bytes: the C library is UTF-8, so the length counts e acute once
      // and the case conversion reaches it. See library/text.md.
      "word=$'\\u00e9t\\u00e9'; print -- multibyte:${#word}:${(U)word}; "
      "print -- redir-last");

  auto environment = request.initEnvironment(6);
  environment.set(0, "PATH=/Desktop/Apps");
  // A HOME deliberately different from where the shell starts, which makes the check above
  // meaningful, since zsh prefers $HOME when it cannot tell the two apart.
  environment.set(1, "HOME=/");
  environment.set(2, "TERM=dumb");
  environment.set(3, "DESKTOP_ZSH_TEST=passed");
  environment.set(4, "PWD=/Desktop");
  const std::string dataRootVariable = "DESKTOP_TEST_DATA_ROOT=" + testDataRoot;
  environment.set(5, dataRootVariable.c_str());
  request.handles.standardIn = desktop::base::Channel(input);
  request.handles.standardOut = desktop::base::Channel(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching zsh failed with %ld.\n", static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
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

// Where the script's redirection cases write. Created here rather than by the shell, so the test is
// of redirection and not of whichever toybox command would create it. Cleaned first in case the
// scratch volume kept files from another boot.
static void clearRedirectionDirectory() {
  const auto directory = onTestData("/redirection");
  for (const char *name : {"out", "appended", "errors", "merged", "copied", "session", "here"}) {
    unlink((directory + "/" + name).c_str());
  }
  rmdir(directory.c_str());
}

static int useZsh() {
  debugf("Running a foreground zsh command script through the Loader:\n");

  clearRedirectionDirectory();
  if (mkdir(onTestData("/redirection").c_str(), 0755)) {
    debugf("  making somewhere for the shell to redirect into said errno %d.\n", errno);
    return 1;
  }

  desktop::base::Channel channel;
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
  desktop::rpc::Stream::Server inputServer(executor, std::move(input.first), canned);
  desktop::rpc::Stream::Server outputServer(executor, std::move(output.first), captured);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(
      zshLauncher(executor, loader, input.second.release(), output.second.release(), failures));
  executor.run();
  transport.close();

  const auto &text = captured.captured();
  const char *expected[] = {
      "start:/Desktop",
      "builtin:passed",
      "function:works",
      "cwd:/Desktop/Apps",
      "/Desktop/Apps/Hello",
      "Hello from Hello",
      "external:7",
      // A relative name a child could only resolve from an inherited directory, printed by a
      // command the shell found on PATH under its own name.
      "Log.schema.json",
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
      // Redirection: what was written, and that the shell still had its own output afterward.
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
      "multibyte:3:\xc3\x89T\xc3\x89",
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

// A terminal served by this program: it responds as the terminal does, gives a child scripted
// keystrokes, and keeps what the child drew, so the line editor can be tested without a person at a
// keyboard.
class TerminalStream : public desktop::rpc::Stream::Service {
  struct ForegroundConnection {
    std::unique_ptr<desktop::base::rpc::Client> transport;
    std::unique_ptr<desktop::rpc::TerminalForeground::Client> client;
  };

public:
  TerminalStream(desktop::base::Executor &executor, std::string typed,
                 std::vector<unsigned> interruptClaims = {})
      : executor_(executor), typed_(std::move(typed)),
        interruptClaims_(std::move(interruptClaims)) {
    publish();
  }

  desktop::base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();
    captured_.append(reinterpret_cast<const char *>(data.begin()), data.size());
    context.results().setWritten(data.size());
    context.reply();
    co_return;
  }

  // Once the script is used up this still returns empty as a safety net, but the test requires the
  // final raw Ctrl-D to make zsh exit before it reaches that fallback.
  desktop::base::rpc::Handled read(ReadContext context) override {
    auto wanted = static_cast<size_t>(context.params().getCount());

    // The real terminal recognizes ISIG Ctrl-C before it becomes a byte. Script the same terminal
    // event here so the end-to-end test reaches the descriptor table and zsh's own handler.
    if (wanted && (position_ < typed_.size()) && (typed_[position_] == '\3')) {
      ++position_;
      context.results().initData(0);
      context.results().setEvent(::ReadEvent::INTERRUPT);
      publish();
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
    publish();
    context.reply();
    co_return;
  }

  // Readable while any of the script is left, set before each reply that consumes some.
  void publish() {
    readiness_.publish(desktop::base::kReadinessWritable |
                       ((position_ < typed_.size()) ? desktop::base::kReadinessReadable : 0));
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

  desktop::base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.handles.event = desktop::base::Event(readiness_.subscribe());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled claimForeground(ClaimForegroundContext context) override {
    clearForeground();
    desktop::base::Channel channel = context.paramHandles.controller.take();
    if (!channel.valid()) {
      context.results().setAccepted(false);
      context.reply();
      co_return;
    }

    foreground_ = std::make_unique<ForegroundConnection>();
    foreground_->transport = std::make_unique<desktop::base::rpc::Client>(
        executor_, std::move(channel), desktop::rpc::TerminalForeground::kInterfaceId);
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

  // How many times something asked to read a key at a time and draw its own line, which is all a
  // line editor needs a terminal for. Once per edited line, so more than one means editing
  // continued after whatever happened between.
  unsigned edits() const { return edits_; }
  unsigned emptyReads() const { return emptyReads_; }
  unsigned foregroundClaims() const { return foregroundClaims_; }
  unsigned interruptReplies() const { return interruptReplies_; }

private:
  desktop::base::Task interruptAfterDelay(unsigned generation) {
    auto timer = desktop::base::Timer::create();
    timer.setAfter(std::chrono::microseconds(50000));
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
      foreground_->transport->close();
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
  desktop::base::ReadinessPublisher readiness_;
};

// Starts an interactive shell on that terminal. No -c and no script: the shell reads lines because
// its input reports being a terminal, which also makes it use ZLE.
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

  request.handles.standardIn = desktop::base::Channel(input);
  request.handles.standardOut = desktop::base::Channel(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching an interactive zsh failed with %ld.\n",
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
  if (co_await desktop::base::Awaitable(executor, child.handle()) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  waiting for the interactive zsh failed.\n");
    ++failures;
  }

  executor.stop();
}

// The line editor end to end: completion, a command, navigation, Delete and Enter.
static int useZle() {
  debugf("Running zsh's line editor against a terminal of this program's own:\n");

  desktop::base::Channel channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;

  // The arithmetic makes the check meaningful: the typed line says 6*7 and the output says 42, so a
  // 42 in the capture means a command ran, not that the line echoed.
  //
  // The external command before it is the point of the first line. Running one takes the path
  // upstream only reaches after fork, where everything assumes a process about to become the
  // command, including turning off the line editor. Nothing forks here, so a shell that runs `true`
  // and still edits did not do that to itself.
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
                          // Delete is CSI 3 ~ from the terminal. It removes the character at the
                          // cursor rather than inserting the trailing tilde into the command.
                          "echo delete:ab\33[D\33[3~\r"
                          // On a nonempty line Ctrl-D remains ZLE's delete-char-or-list widget.
                          "echo xy\33[D\4\r"
                          // On an empty line the same raw byte tells ZLE to exit.
                          "\4",
                          {3, 4, 5});

  // Two channels and one terminal behind them, since a process gets a stream per descriptor, and
  // this is one screen and one keyboard, as the terminal is.
  auto in = desktop::base::Channel::create();
  auto out = desktop::base::Channel::create();
  desktop::rpc::Stream::Server reading(executor, std::move(in.first), terminal);
  desktop::rpc::Stream::Server writing(executor, std::move(out.first), terminal);
  reading.start();
  writing.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(
      zleLauncher(executor, loader, in.second.release(), out.second.release(), failures));
  executor.run();
  transport.close();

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

  // Twice: once as typed, and once as recalled by the up arrow.
  if (ran != 2) {
    debugf("  the command ran %llu time(s) instead of twice.\n",
           static_cast<unsigned long long>(ran));
    ++failures;
  }

  // A completed line also appears in ZLE's redraw stream. Require the transformed command output on
  // a line of its own, which shows the completion was accepted and executed.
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
  if (!hasOutputLine("delete:a")) {
    debugf("  Delete did not remove the character at ZLE's cursor.\n");
    ++failures;
  }

  // TERM=xterm-256color reports 256 colors, and zsh also knows the conventional true-color form.
  // These are the exact sequences the terminal parser consumes, checked here before a screen
  // removes them.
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

// Runs one toybox command as a child and captures its output.
//
// The image is named by argv[0], as a shell does, which makes both ways of reaching a command the
// same launch: "toybox" is the multicall binary with the command in argv[1], and every other name
// in /Desktop/Apps is a link to that binary, which reads the name from argv[0].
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
  const std::string temporaryDirectory = "TMPDIR=" + onTestData("/toys");
  environment.set(2, temporaryDirectory.c_str());
  request.handles.standardOut = desktop::base::Channel(output);
  request.handles.standardError = desktop::base::Channel(errors);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching toybox failed with %ld.\n", static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
  if (co_await desktop::base::Awaitable(executor, child.handle()) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  waiting for toybox failed.\n");
    ++failures;
  } else {
    desktop::base::processGetExitCode(child.handle(), &code);
  }

  executor.stop();
}

// One command from start to finish. A separate launch per command rather than one shell running
// several, so this tests toybox and the Loader but not zsh.
static std::string runToybox(const std::vector<std::string> &command, long &code, int &failures) {
  desktop::base::Channel channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    ++failures;
    return {};
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    ++failures;
    return {};
  }

  // A channel for each stream, with one capture behind both. A failing command explains why on
  // stderr, and capturing only stdout would show an unexplained failure.
  //
  // Two channels, not one duplicated handle: the descriptor table builds a client per standard
  // stream, each with its own transaction numbering, so two on one endpoint would issue colliding
  // identifiers, and a reply matched by the wrong client would leave the right one waiting forever.
  // It only shows when a child writes to both.
  auto out = desktop::base::Channel::create();
  auto error = desktop::base::Channel::create();

  CapturedStream captured;
  desktop::rpc::Stream::Server outServer(executor, std::move(out.first), captured);
  desktop::rpc::Stream::Server errorServer(executor, std::move(error.first), captured);
  outServer.start();
  errorServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(toyboxLauncher(executor, loader, out.second.release(), error.second.release(),
                                command, code, failures));
  executor.run();
  transport.close();

  return captured.captured();
}

// The openssl command: that it runs against the installed libraries, finds its configuration and
// computes what the library does.
static int useOpenSslProgram() {
  int failures = 0;
  auto expect = [&](const std::vector<std::string> &command, const char *wanted) {
    long code = -1;
    auto output = runToybox(command, code, failures);
    if (code != 0 || output.find(wanted) == std::string::npos) {
      desktop::base::logError("openssl %s exited %ld; output: %s", command[1].c_str(), code,
                              output.c_str());
      ++failures;
    }
  };

  expect({"openssl", "version", "-d"}, "OPENSSLDIR: \"/Desktop/Data/ssl\"");
  expect({"openssl", "dgst", "-sha256", "/Desktop/Test/Sectors.txt"}, "SHA2-256(");
  expect({"openssl", "list", "-providers"}, "default");
  return failures;
}

// The curl command against the HTTP and HTTPS fixtures tools/run.py serves from the host (see
// FixtureHandler there): plain and verified fetches, a redirect, compressed and posted bodies, a
// download to a file, and a certificate for another name refused. Only with a network attached.
static int useCurl() {
  int failures = 0;
  auto expect = [&](const std::vector<std::string> &command, long wanted, const char *output) {
    long code = -1;
    auto printed = runToybox(command, code, failures);
    if (code != wanted || (output && printed != output)) {
      desktop::base::logError("curl %s exited %ld, wanted %ld; output: %s", command.back().c_str(),
                              code, wanted, printed.c_str());
      ++failures;
    }
    return printed;
  };

  auto version = expect({"curl", "--version"}, 0, nullptr);
  for (const auto *part :
       {"OpenSSL/3.5.9", "zlib/", "https", "IPv6", "threadsafe", "UnixSockets"}) {
    if (version.find(part) == std::string::npos) {
      desktop::base::logError("curl --version does not mention %s: %s", part, version.c_str());
      ++failures;
    }
  }

  // --unix-socket, which needs no network: Python answers one request on a name in /tmp, and runs
  // curl against it. The line ends are built from bytes, since an escape would be interpreted
  // once by the C compiler and once by Python.
  long code = -1;
  auto local =
      runToybox({"python", "-c",
                 "import os, socket, subprocess, threading\n"
                 "path = '/tmp/curl-socket'\n"
                 "s = socket.socket(socket.AF_UNIX)\n"
                 "s.bind(path)\n"
                 "s.listen()\n"
                 "end = bytes([13, 10])\n"
                 "def serve():\n"
                 "    c, _ = s.accept()\n"
                 "    c.recv(4096)\n"
                 "    c.sendall(end.join([b'HTTP/1.1 200 OK', b'Content-Length: 6',\n"
                 "                        b'Connection: close', b'', b'local' + end[1:]]))\n"
                 "    c.close()\n"
                 "t = threading.Thread(target=serve)\n"
                 "t.start()\n"
                 "r = subprocess.run(['curl', '-sS', '--unix-socket', path,\n"
                 "                    'http://localhost/'], capture_output=True)\n"
                 "t.join()\n"
                 "os.unlink(path)\n"
                 "print(r.returncode, r.stdout.decode().strip(), r.stderr.decode())\n"},
                code, failures);
  if (code != 0 || local.find("0 local") == std::string::npos) {
    desktop::base::logError("curl --unix-socket exited %ld: %s", code, local.c_str());
    ++failures;
  }

  auto http = desktop::base::commandLineOption("nethttp");
  auto https = desktop::base::commandLineOption("nethttps");
  if (!http || http->empty() || !https || https->empty()) {
    if (desktop::base::commandLineOption("nettest") == "required") {
      desktop::base::logError("The run attached a network but named no HTTP server.");
      ++failures;
    }
    return failures;
  }

  auto plain = "http://10.0.2.2:" + *http;
  auto secure = "https://10.0.2.2:" + *https;
  const char *hello = "hello from the fixture\n";
  expect({"curl", "-sS", plain + "/hello"}, 0, hello);
  expect({"curl", "-sS", secure + "/hello"}, 0, hello);
  expect({"curl", "-sSL", secure + "/redirect"}, 0, hello);
  expect({"curl", "-sS", "--compressed", plain + "/gzip"}, 0, hello);
  expect({"curl", "-sS", "--data-binary", "posted", secure + "/echo"}, 0, "posted");
  expect({"curl", "-sS", "-w", "%{http_code}", plain + "/missing"}, 0, "not found\n404");

  // Four megabytes to a file, which takes the transfer through many reads and writes.
  auto file = onTestData("/curl-download");
  expect(
      {"curl", "-sS", "-o", file, "-w", "%{http_code} %{size_download}", secure + "/bytes/4194304"},
      0, "200 4194304");
  struct stat information = {};
  if (stat(file.c_str(), &information) || information.st_size != 4194304) {
    desktop::base::logError("curl wrote %lld bytes, not 4194304.",
                            static_cast<long long>(information.st_size));
    ++failures;
  }
  unlink(file.c_str());

  // The fixture's certificate names 10.0.2.2 and localhost, so a connection that asked for
  // wrong.test is refused as CURLE_PEER_FAILED_VERIFICATION.
  expect({"curl", "-sS", "--resolve", "wrong.test:" + *https + ":10.0.2.2",
          "https://wrong.test:" + *https + "/hello"},
         60, nullptr);
  return failures;
}

// OpenSSH's programs. ssh-keygen makes and reads keys without a network. With one, the suite logs
// in to the sshd tools/run.py starts on the host (start_ssh_server there), whose client and host
// keys it fetches from the HTTP fixture since they are made for each run: a command, a host key
// learned and one refused, and files copied there and back by scp and by sftp, which start ssh
// themselves.
static int useSsh() {
  int failures = 0;
  auto run = [&](const std::vector<std::string> &command, long wanted, const char *contains) {
    long code = -1;
    auto printed = runToybox(command, code, failures);
    if (code != wanted || (contains && printed.find(contains) == std::string::npos)) {
      desktop::base::logError("%s exited %ld, wanted %ld; output: %s", command.front().c_str(),
                              code, wanted, printed.c_str());
      ++failures;
    }
    return printed;
  };
  auto read = [](const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };

  const auto directory = onTestData("/ssh");
  mkdir(directory.c_str(), 0755);
  const auto made = directory + "/made";
  unlink(made.c_str());
  unlink((made + ".pub").c_str());

  run({"ssh", "-V"}, 0, "OpenSSH_10.5p1, OpenSSL 3.5.9");
  run({"ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "made-here", "-f", made}, 0, nullptr);
  run({"ssh-keygen", "-l", "-f", made + ".pub"}, 0, "made-here (ED25519)");
  auto derived = run({"ssh-keygen", "-y", "-f", made}, 0, nullptr);
  auto written = read(made + ".pub");
  if (written.empty() || written.rfind(derived.substr(0, derived.find_last_not_of("\n") + 1), 0)) {
    desktop::base::logError("ssh-keygen -y gave \"%s\" for \"%s\".", derived.c_str(),
                            written.c_str());
    ++failures;
  }
  run({"ssh-keygen", "-q", "-t", "ecdsa", "-N", "", "-f", directory + "/ecdsa"}, 0, nullptr);
  unlink((directory + "/ecdsa").c_str());
  unlink((directory + "/ecdsa.pub").c_str());

  auto port = desktop::base::commandLineOption("netssh");
  auto user = desktop::base::commandLineOption("netsshuser");
  auto remote = desktop::base::commandLineOption("netsshdir");
  auto http = desktop::base::commandLineOption("nethttp");
  if (!port || port->empty() || !user || !remote || !http) {
    desktop::base::logInfo("No SSH server was named; skipping the connection checks.");
    return failures;
  }

  const auto key = directory + "/client";
  const auto hostKey = directory + "/host.pub";
  const auto fixture = "http://10.0.2.2:" + *http + "/ssh/";
  run({"curl", "-sS", "-o", key, fixture + "client"}, 0, nullptr);
  run({"curl", "-sS", "-o", hostKey, fixture + "host.pub"}, 0, nullptr);

  // A known_hosts line for the fixture: "[10.0.2.2]:port type key", the host key less its comment.
  auto host = read(hostKey);
  host = host.substr(0, host.rfind(' '));
  const auto known = directory + "/known_hosts";
  std::ofstream(known, std::ios::trunc) << "[10.0.2.2]:" << *port << " " << host << "\n";

  auto options = [&](const std::string &knownHosts, const char *checking) {
    return std::vector<std::string>{"-F", "none",
                                    "-o", "BatchMode=yes",
                                    "-o", std::string("StrictHostKeyChecking=") + checking,
                                    "-o", "UserKnownHostsFile=" + knownHosts,
                                    "-o", "IdentitiesOnly=yes",
                                    "-i", key};
  };
  auto ssh = [&](const std::string &knownHosts, const char *checking, const std::string &command) {
    std::vector<std::string> line{"ssh", "-n"};
    for (auto &option : options(knownHosts, checking)) {
      line.push_back(option);
    }
    for (const auto &part :
         {std::string("-p"), *port, std::string("-l"), *user, std::string("10.0.2.2"), command}) {
      line.push_back(part);
    }
    return line;
  };

  run(ssh(known, "yes", "echo hello over ssh"), 0, "hello over ssh");

  // An unknown host is learned under accept-new, and recognized from then on.
  const auto learned = directory + "/learned_hosts";
  unlink(learned.c_str());
  run(ssh(learned, "accept-new", "true"), 0, nullptr);
  if (read(learned).find(host.substr(host.find(' ') + 1)) == std::string::npos) {
    desktop::base::logError("ssh did not record the host key: %s", read(learned).c_str());
    ++failures;
  }
  run(ssh(learned, "yes", "true"), 0, nullptr);

  // A host presenting another key than the one recorded is refused.
  const auto wrong = directory + "/wrong_hosts";
  std::ofstream(wrong, std::ios::trunc) << "[10.0.2.2]:" << *port << " " << derived;
  run(ssh(wrong, "yes", "true"), 255, "HOST IDENTIFICATION HAS CHANGED");

  // Files there and back, through ssh started by scp (over the SFTP protocol, scp's default) and by
  // sftp.
  const auto original = directory + "/original";
  {
    std::ofstream out(original, std::ios::binary | std::ios::trunc);
    for (int index = 0; index < 300 * 1024; ++index) {
      out.put(static_cast<char>((index * 7) % 251));
    }
  }
  const auto there = *user + "@10.0.2.2:" + *remote;
  auto scp = std::vector<std::string>{"scp", "-P", *port};
  for (auto &option : options(known, "yes")) {
    scp.push_back(option);
  }
  auto upload = scp;
  upload.push_back(original);
  upload.push_back(there + "/by-scp");
  run(upload, 0, nullptr);
  auto download = scp;
  download.push_back(there + "/by-scp");
  download.push_back(directory + "/from-scp");
  run(download, 0, nullptr);
  if (read(directory + "/from-scp") != read(original)) {
    desktop::base::logError("scp did not bring back what it sent.");
    ++failures;
  }

  const auto batch = directory + "/batch";
  std::ofstream(batch, std::ios::trunc)
      << "put " << original << " " << *remote << "/by-sftp\n"
      << "ls " << *remote << "\n"
      << "get " << *remote << "/by-sftp " << directory << "/from-sftp\n";
  auto sftp = std::vector<std::string>{"sftp", "-b", batch, "-P", *port};
  for (auto &option : options(known, "yes")) {
    sftp.push_back(option);
  }
  sftp.push_back(*user + "@10.0.2.2");
  run(sftp, 0, "by-scp");
  if (read(directory + "/from-sftp") != read(original)) {
    desktop::base::logError("sftp did not bring back what it sent.");
    ++failures;
  }

  for (const auto *name :
       {"/made", "/made.pub", "/client", "/host.pub", "/known_hosts", "/learned_hosts",
        "/wrong_hosts", "/original", "/from-scp", "/from-sftp", "/batch"}) {
    unlink((directory + name).c_str());
  }
  rmdir(directory.c_str());
  return failures;
}

// The system jq executable, including upstream's evaluator and regex suites.
// CLI checks use exact output so formatting, EOF handling and exit statuses are
// part of the contract; the upstream suites report their own failed assertions.
namespace desktop::sqlite_test {
int usesSqlite(const std::string &root);
int sqliteChild(const char *request);
} // namespace desktop::sqlite_test

// SQLite: the shell, Python's module, and the C API from two connections and a child process on
// the data volume and in /tmp. See ports/sqlite/README.md.
static int useSqlite() {
  int failures = 0;
  auto expect = [&](const std::vector<std::string> &command, long wanted,
                    const char *wantedOutput) {
    long code = -1;
    auto output = runToybox(command, code, failures);
    if (code != wanted || (wantedOutput && output != wantedOutput)) {
      desktop::base::logError("sqlite3 command %s exited %ld, wanted %ld; output: %s",
                              command.back().c_str(), code, wanted, output.c_str());
      ++failures;
    }
  };

  const auto database = onTestData("/sqlite-shell.db");
  unlink(database.c_str());
  expect({"sqlite3", database,
          "CREATE TABLE notes(id INTEGER PRIMARY KEY, body TEXT);"
          "INSERT INTO notes(body) VALUES ('first'), ('second');"
          "SELECT id || ':' || body FROM notes ORDER BY id;"},
         0, "1:first\n2:second\n");
  expect({"sqlite3", database, "SELECT count(*) FROM notes;"}, 0, "2\n");

  // What the library was built with: JSON, FTS5, R*Tree and the math functions.
  expect({"sqlite3", ":memory:",
          "SELECT json_extract('{\"a\":[1,2,3]}', '$.a[2]'), round(sqrt(16));"
          "CREATE VIRTUAL TABLE words USING fts5(body);"
          "INSERT INTO words VALUES ('the quick brown fox'), ('lazy dogs');"
          "SELECT body FROM words WHERE words MATCH 'quick';"
          "CREATE VIRTUAL TABLE boxes USING rtree(id, x0, x1);"
          "INSERT INTO boxes VALUES (1, 0, 10);"
          "SELECT id FROM boxes WHERE x0 <= 5 AND x1 >= 5;"},
         0, "3|4.0\nthe quick brown fox\n1\n");
  expect({"sqlite3", database, "SELECT * FROM missing;"}, 1, nullptr);
  unlink(database.c_str());

  expect({"python", "-c",
          "import sqlite3\n"
          "c = sqlite3.connect(':memory:')\n"
          "c.execute('CREATE TABLE t(x)')\n"
          "c.executemany('INSERT INTO t VALUES (?)', [(1,), (2,), (3,)])\n"
          "print(sqlite3.sqlite_version, c.execute('SELECT sum(x) FROM t').fetchone()[0])\n"},
         0, (std::string(SQLITE_VERSION) + " 6\n").c_str());

  failures += desktop::sqlite_test::usesSqlite(testDataRoot);
  failures += desktop::sqlite_test::usesSqlite("/tmp");
  return failures;
}

static int useJq() {
  int failures = 0;
  auto expect = [&](const std::vector<std::string> &command, long wanted,
                    const char *wantedOutput) {
    long code = -1;
    auto output = runToybox(command, code, failures);
    if (code != wanted || (wantedOutput && output != wantedOutput)) {
      desktop::base::logError("jq command %s exited %ld, wanted %ld; output: %s",
                              command.back().c_str(), code, wanted, output.c_str());
      ++failures;
    }
  };

  // Evaluation alone, one result to a line from a single launch: arithmetic, math and date
  // builtins over the C library, including leap-year day numbers and times before the epoch.
  expect({"jq", "-nc",
          "([range(4)] | map(. * .) | add),"
          " [(81 | sqrt), (2 | exp10), (12 | significand), scalb(3; 2)],"
          " (\"2000-01-02T00:00:00Z\" | fromdateiso8601 | [., strftime(\"%Y-%m-%d\")]),"
          " ([\"1900-03-01T00:00:00Z\", \"2000-03-01T00:00:00Z\", \"2100-03-01T00:00:00Z\"]"
          " | map(fromdateiso8601 | gmtime[7])),"
          " ([-1,-86400,-86401] | map(strftime(\"%Y-%m-%dT%H:%M:%SZ\"))),"
          " (\"Thu Jan  1 00:00:00 1970\" | strptime(\"%c\") | mktime)"},
         0,
         "14\n[9,100,1.5,12]\n[946771200,\"2000-01-02\"]\n[59,60,59]\n"
         "[\"1969-12-31T23:59:59Z\",\"1969-12-31T00:00:00Z\",\"1969-12-30T23:59:59Z\"]\n0\n");
  expect({"zsh", "-fc", "TZ=UTC0 jq -nc '-1 | localtime'"}, 0, "[1969,11,31,23,59,59,3,364]\n");
  expect({"jq", "-nr", "\"héllo 世界\" | capture(\"(?<word>世界)\").word"}, 0, "世界\n");
  expect({"jq", "-n", "-e", "true"}, 0, "true\n");
  expect({"jq", "-n", "-e", "false"}, 1, "false\n");
  expect({"jq", "-n", "-e", "empty"}, 4, "");
  expect({"jq", "-n", "halt_error(7)"}, 7, "");
  expect({"jq", "-n", "["}, 3, nullptr);
  expect({"jq", ".", "/Desktop/Test/jq/no-such-file.json"}, 2, nullptr);
  expect({"jq", "-nc", "--arg", "name", "sample", "--argjson", "value", "42",
          "{name: $name, value: $value}"},
         0, "{\"name\":\"sample\",\"value\":42}\n");

  const auto directory = onTestData("/jq");
  const auto data = directory + "/input.json";
  const auto filter = directory + "/filter.jq";
  mkdir(directory.c_str(), 0755);
  {
    std::ofstream out(data);
    out << "{\"items\":[1,2,3]}\n{\"items\":[4]}\n";
    std::ofstream program(filter);
    program << "[.[] | .items[]] | add\n";
    if (!out || !program) {
      desktop::base::logError("jq fixtures could not be written.");
      ++failures;
    }
  }
  expect({"jq", "-cs", "-f", filter, data}, 0, "10\n");
  expect({"jq", "-nc", "--slurpfile", "records", data, "$records | length"}, 0, "2\n");
  expect({"jq", "-nr", "--rawfile", "text", filter, "$text"}, 0, "[.[] | .items[]] | add\n\n");
  expect({"zsh", "-fc", "toybox printf '%s\\n' '{\"a\":1}' '{\"a\":2}' | jq -c '.a'"}, 0, "1\n2\n");
  expect({"zsh", "-fc", "toybox printf 'alpha\\nbeta\\n' | jq -Rsc 'split(\"\\n\")[:-1]'"}, 0,
         "[\"alpha\",\"beta\"]\n");
  expect({"zsh", "-fc", "toybox printf '[1,2]' | jq --stream -c ."}, 0,
         "[[0],1]\n[[1],2]\n[[1]]\n");
  expect({"zsh", "-fc", "toybox printf '{broken' | jq ."}, 5, nullptr);
  unlink(data.c_str());
  unlink(filter.c_str());
  rmdir(directory.c_str());

  // man.test and manonig.test, generated from the manual's examples, are left out: they mostly
  // repeat builtins these cover, and took about a quarter of the upstream suites' time.
  for (const char *suite : {"jq.test", "onig.test", "optional.test"}) {
    desktop::base::logInfo("Running jq upstream %s.", suite);
    long code = -1;
    const auto script =
        std::string(
            "PAGER=less LC_ALL=C jq -L /Desktop/Test/jq/modules --run-tests /Desktop/Test/jq/") +
        suite;
    const auto output = runToybox({"zsh", "-fc", script}, code, failures);
    if (code) {
      desktop::base::logError("jq upstream suite %s exited %ld.", suite, code);
      // Keep failures readable without dumping every passing upstream case.
      size_t start = 0;
      while (start < output.size()) {
        auto end = output.find('\n', start);
        if (end == std::string::npos)
          end = output.size();
        const auto line = output.substr(start, end - start);
        if (line.starts_with("***") || line.find("failed") != std::string::npos) {
          desktop::base::logError("  %s", line.c_str());
        }
        start = end + 1;
      }
      ++failures;
    } else {
      desktop::base::logInfo("jq upstream %s passed.", suite);
    }
  }
  return failures;
}

// CPython, run like anything else in /Desktop/Apps.
//
// The interpreter starts, evaluates, and exits with the requested status. Starting is not a
// formality: Python/bootstrap_hash.c seeds hash randomization first and gives up if it cannot, so
// the first check also shows getentropy works over the kernel's generator. Later checks cover
// built-in and frozen modules, the standard library zip, extension modules, files, threads, pipes
// and subprocesses.
//
// runToybox launches whatever argv[0] names, as noted above useStatsUtilities, so this needs no
// launcher of its own.
static int usePython() {
  int failures = 0;
  long code = 0;

  auto expect = [&](const std::vector<std::string> &command, long wanted,
                    const char *wantedOutput) {
    code = -1;
    auto output = runToybox(command, code, failures);

    // logError rather than debugf, as useZle does: the logger runs at info and drops debugf, so a
    // failing check would otherwise only say that it failed. The interpreter's output, often a
    // traceback, is the diagnosis.
    // A script is named by its first line, and what it should have printed is in the code.
    auto name = std::string_view(command[2]).substr(0, command[2].find('\n'));
    bool wrongCode = (code != wanted);
    bool wrongOutput = wantedOutput && (output.find(wantedOutput) == std::string::npos);
    if (wrongCode) {
      desktop::base::logError("python %.*s exited %ld, wanted %ld", static_cast<int>(name.size()),
                              name.data(), code, wanted);
      ++failures;
    }

    if (wrongOutput) {
      desktop::base::logError("python %.*s did not print what it should have",
                              static_cast<int>(name.size()), name.data());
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

  // Each of these starts an interpreter of its own, since what they check is how the process
  // starts, exits or is invoked.
  //
  // It starts, and one arithmetic line exercises the compiler, evaluator and object model.
  expect({"python", "-c", "print(1 + 1)"}, 0, "2");

  // An exit status a caller can read, which makes the interpreter usable from a shell.
  expect({"python", "-c", "raise SystemExit(3)"}, 3, nullptr);

  // A traceback rather than a silent exit, on the stream tracebacks belong on.
  expect({"python", "-c", "raise ValueError('deliberate')"}, 1, "ValueError: deliberate");

  // -m, which is runpy: a frozen module reaching into the zip for the module to run.
  expect({"python", "-m", "json.tool", "--help"}, 0, "usage");

  // Everything else runs several checks to an interpreter, each printing one line, since starting
  // the interpreter is most of what a check costs. A failure logs the whole output, so the first
  // line that differs, or a traceback, says which check broke.
  //
  // What is built into the image or frozen into it.
  expect({"python", "-c",
          // The frozen import system, reached through a frozen rather than built-in module:
          // Python/frozen_modules and zipimport's half of the loader working without any file
          // system.
          "import os, posixpath, stat\n"
          "print(posixpath.join('a', 'b'))\n"
          // Built-in extension modules, including two that needed real system support: time
          // reaches the ClockGet sysdep and os.urandom the kernel's generator.
          "import time\n"
          "print(time.time() > 0)\n"
          "print(len(set(os.urandom(64))) > 1)\n"
          // Threads are real rather than emulated (library/base/mlibc/thread.cpp), so the
          // interpreter can use them.
          "import threading\n"
          "r = []\n"
          "t = threading.Thread(target=lambda: r.append(7))\n"
          "t.start()\n"
          "t.join()\n"
          "print(r)\n"
          // Text: the compiled-in codecs, and UTF-8 for file names and the default text
          // encoding, since the C locale is UTF-8 (library/text.md). Written without escapes on
          // either side, since an escape would be interpreted once by the C compiler and once by
          // Python, differently.
          "print(chr(233).encode('utf-8') == bytes([195, 169]))\n"
          "import sys, locale\n"
          "print(sys.getfilesystemencoding(), locale.getpreferredencoding())\n"
          // Reading a file, through the descriptor table in library/base-cpp/files.cpp via _io
          // rather than the C library's stdio.
          "print(open('/Desktop/Settings/System/Log.schema.json').read().find('level') >= 0)\n"},
         0, "a/b\nTrue\nTrue\n[7]\nTrue\nutf-8 utf-8\nTrue\n");

  // Time zones: zoneinfo reading the installed database through the TZPATH sysconfig reports,
  // and time.localtime the C library's zone from TZ. See services/time.md.
  expect({"zsh", "-fc",
          "TZ=Asia/Kolkata python -c \"from zoneinfo import ZoneInfo\n"
          "from datetime import datetime\n"
          "print(datetime.fromtimestamp(1783000000, ZoneInfo('America/New_York')).isoformat())\n"
          "import time\n"
          "print(time.strftime('%H:%M %Z', time.localtime(0)))\""},
         0, "2026-07-02T09:46:40-04:00\n05:30 IST\n");

  // The standard library, from the zip beside the binary: zipimport reading
  // /Desktop/Apps/python314.zip from a sealed volume.
  expect({"python", "-c",
          "import json\n"
          "print(json.loads(json.dumps({'a': [1, 2]})))\n"
          "import re\n"
          "print(re.findall(r'[0-9]+', 'a12b345'))\n"
          "import datetime\n"
          "print(datetime.date(2026, 9, 8).isoformat())\n"
          "import pathlib\n"
          "print(pathlib.Path('/Desktop/Apps').name)\n"
          "import collections\n"
          "print(collections.Counter('aab')['a'])\n"
          "import textwrap\n"
          "print(textwrap.shorten('a b c d', 5))\n"
          // A module whose pure-Python half imports a C accelerator at import time, so this tests
          // both.
          "import hashlib\n"
          "print(hashlib.sha256(b'abc').hexdigest()[:8])\n"
          // Extension modules not built into the image: files on the volume beside it, found on
          // sys.path and opened by the Loader. json and select already use this path; these
          // checks show where a module came from, distinguishing loaded from linked-in modules.
          "import _json, sys\n"
          "print(_json.__file__.startswith(sys.path[-1]), _json.__file__.endswith('.so'))\n"
          "import _io\n"
          "print(_io.__spec__.origin)\n"
          // The import system only offers this because HAVE_DYNAMIC_LOADING is set: without it
          // there is no ExtensionFileLoader, and the directory above would hold files nothing
          // reads.
          "import _imp\n"
          "print(_imp.extension_suffixes()[0].endswith('.so'))\n"
          // The largest of them, and one nothing else uses: tables that would otherwise be in
          // every image whether needed or not.
          "import unicodedata\n"
          "print(unicodedata.name('A'))\n"
          // The library reading the file system rather than only itself: os.scandir over the
          // dirent d_type library/base-cpp/files.cpp fills in.
          "import os\n"
          "print('python' in os.listdir('/Desktop/Apps'))\n"
          // Writing, which /Desktop is sealed against and /Home is not. meson.build sets HOME to
          // /Home.
          "p = '/Home/python-test.txt'\n"
          "open(p, 'w').write('written')\n"
          "print(open(p).read())\n"
          "os.unlink(p)\n"},
         0,
         "{'a': [1, 2]}\n['12', '345']\n2026-09-08\nApps\n2\n[...]\nba7816bf\nTrue True\n"
         "built-in\nTrue\nLATIN CAPITAL LETTER A\nTrue\nwritten\n");

  // The sysdeps this port added, checked from the side that needs them.
  //
  // sysconf is answered by the Sysconf sysdep from the kernel rather than a constant: meson.build
  // starts QEMU with -smp 4, but smp= on the boot command line decides how many processors start,
  // and a constant would fail on a machine started with fewer.
  desktop::SystemProcessorInfo processors[desktop::kMaxProcessorInfoCount];
  uint64_t processorUptime = 0;
  size_t processorCount = desktop::kMaxProcessorInfoCount;
  if (desktop::base::systemProcessorInfo(processors, &processorCount, &processorUptime) !=
      desktop::SystemCallError::kSuccess) {
    desktop::base::logError("The kernel did not say how many processors there are.");
    ++failures;
  }
  auto sysdeps = "True\nTrue\n" + std::to_string(processorCount) + "\n4096\n";
  expect({"python", "-c",
          // select() is the Pselect sysdep, built on the readiness loop poll() uses. Both are
          // asked about a regular file, which is always ready, so this checks the bitmap-to-list
          // conversion rather than waiting.
          "import os, select\n"
          "f = open('/Desktop/Settings/System/Log.schema.json')\n"
          "print(select.select([f], [], [], 0)[0] == [f])\n"
          "p = select.poll()\n"
          "p.register(f.fileno(), select.POLLIN)\n"
          "print(len(p.poll(0)) == 1)\n"
          "print(os.cpu_count())\n"
          // The page size still comes from mlibc's own table: the sysdep answers EINVAL for it,
          // letting the table stand. This catches the sysdep answering a question it should pass
          // on.
          "print(os.sysconf('SC_PAGESIZE'))\n"},
         0, sysdeps.c_str());

  // Concurrent file I/O and pipes.
  expect({"python", "-c",
          // Several threads reading files at once. CPython releases the GIL around reads, so four
          // threads are inside library/base-cpp/files.cpp at once, each on a description of its
          // own; see services/files.md#libc-descriptors-and-concurrency.
          "import errno, os, select, stat, threading\n"
          "seen = []\n"
          "def work():\n"
          "    for _ in range(20):\n"
          "        seen.append(len(open('/Desktop/Settings/System/Log.schema.json').read()))\n"
          "ts = [threading.Thread(target=work) for _ in range(4)]\n"
          "[t.start() for t in ts]\n"
          "[t.join() for t in ts]\n"
          "print(len(seen) == 80 and len(set(seen)) == 1)\n"
          // os.pread and os.pwrite, at an offset and leaving the position alone, which needs
          // HAVE_PREAD and HAVE_PWRITE in ports/python/pyconfig.h.
          "f = os.open('/tmp/python-pread', os.O_CREAT | os.O_TRUNC | os.O_RDWR)\n"
          "os.pwrite(f, b'abcdef', 0)\n"
          "os.pwrite(f, b'XY', 2)\n"
          "print(os.pread(f, 6, 0).decode(), os.lseek(f, 0, os.SEEK_CUR))\n"
          "os.close(f)\n"
          "os.unlink('/tmp/python-pread')\n"
          // Pipes: two descriptors over a buffer in this process. A round trip in one thread
          // first, which needs no waiting since five bytes fit.
          "r, w = os.pipe()\n"
          "os.write(w, b'hello')\n"
          "print(os.read(r, 5).decode())\n"
          // Nonblocking ends, as an event loop's wakeup pipe uses them: an empty read and a full
          // write fail at once rather than wait, and the flag reads back through fcntl.
          "r, w = os.pipe()\n"
          "os.set_blocking(r, False)\n"
          "os.set_blocking(w, False)\n"
          "try:\n"
          "    os.read(r, 1)\n"
          "except BlockingIOError:\n"
          "    print('empty')\n"
          "n = 0\n"
          "try:\n"
          "    while True:\n"
          "        n += os.write(w, b'x' * 4096)\n"
          "except BlockingIOError:\n"
          "    pass\n"
          "print(n, os.get_blocking(w), len(os.read(r, 100000)))\n"
          // Its type, which stdio asks of every descriptor: a fifo, not a terminal, and not
          // seekable.
          "r, w = os.pipe()\n"
          "print(stat.S_ISFIFO(os.fstat(r).st_mode), os.isatty(r))\n"
          // End of file, which is the last writer closing rather than anything the reader is
          // sent.
          "os.close(w)\n"
          "print(os.read(r, 16) == b'')\n"
          // A duplicate is another descriptor on the same end, so the pipe is not finished until
          // both close. This is what files.cpp's reference counting is for; getting it wrong
          // reports end of file while a writer remains.
          "r, w = os.pipe()\n"
          "d = os.dup(w)\n"
          "os.close(w)\n"
          "os.write(d, b'still here')\n"
          "print(os.read(r, 32).decode())\n"
          // More than the buffer holds, across two threads: the writer fills 64 KB then waits for
          // the reader to make room. This only completes if the waiting releases the descriptor
          // table's lock, the constraint services/files.md records.
          "r, w = os.pipe()\n"
          "payload = bytes(range(256)) * 2048\n"
          "def fill():\n"
          "    os.write(w, payload)\n"
          "    os.close(w)\n"
          "t = threading.Thread(target=fill)\n"
          "t.start()\n"
          "got = b''\n"
          "while True:\n"
          "    chunk = os.read(r, 4096)\n"
          "    if not chunk: break\n"
          "    got += chunk\n"
          "t.join()\n"
          "print(got == payload, len(got))\n"
          // Writing with no reader left. POSIX also raises SIGPIPE; nothing here delivers
          // signals other than those a terminal read requests, so the error is the whole answer,
          // as a caller ignoring SIGPIPE sees anywhere.
          "r, w = os.pipe()\n"
          "os.close(r)\n"
          "try:\n"
          "    os.write(w, b'nobody')\n"
          "    print('no error')\n"
          "except OSError as error:\n"
          "    print(error.errno == errno.EPIPE)\n"
          // Readiness without waiting, which makes a pipe pollable: empty is not readable,
          // written-to is.
          "r, w = os.pipe()\n"
          "before = select.select([r], [], [], 0)[0]\n"
          "os.write(w, b'x')\n"
          "after = select.select([r], [], [], 0)[0]\n"
          "print(before == [] and after == [r])\n"},
         0,
         "True\nabXYef 0\nhello\nempty\n65536 False 65536\nTrue False\nTrue\nstill here\n"
         "True 524288\n"
         "True\nTrue\n");

  // Starting a child, which is what ports/python/_posixsubprocess.cpp provides.
  //
  // Lib/subprocess.py is upstream's, unpatched: everything below goes through Popen, which creates
  // pipes with os.pipe(), starts the child with the function this port supplies, and collects it
  // with os.waitpid(). toybox is the child since it is already on the volume and prints exactly
  // what it is told.
  expect({"python", "-c",
          "import subprocess\n"
          "r = subprocess.run(['toybox', 'echo', 'from-a-child'], capture_output=True)\n"
          "print(r.returncode, r.stdout.decode().strip())\n"
          // The child's exit status, which waitFor converts into the form WIFEXITED and
          // WEXITSTATUS read.
          "print(subprocess.run(['toybox', 'false']).returncode)\n"
          // Standard error separately from standard output: two served streams, and so two
          // threads in this process.
          "r = subprocess.run(['toybox', 'ls', '/Desktop/Nowhere'], capture_output=True)\n"
          "print(r.returncode != 0, b'Nowhere' in r.stderr)\n"
          // Input as well as output: the parent writes into one pipe while the child's output
          // returns through another, which a single serving thread could not do, since serving
          // the child's input would block the thread its output needed.
          "r = subprocess.run(['toybox', 'cat'], input=b'through-a-pipe', capture_output=True)\n"
          "print(r.stdout.decode())\n"
          // More than the pipe holds, so both sides must wait for each other.
          "payload = b'x' * 300000\n"
          "r = subprocess.run(['toybox', 'cat'], input=payload, capture_output=True)\n"
          "print(r.stdout == payload, len(r.stdout))\n"
          // check_output, the form most callers use.
          "print(subprocess.check_output(['toybox', 'echo', 'checked']).decode().strip())\n"
          // A name the Loader cannot resolve. subprocess learns of it through the error pipe the
          // child would have written; nothing here execs, so this port writes it instead.
          "try:\n"
          "    subprocess.run(['no-such-program-at-all'])\n"
          "    print('no error')\n"
          "except OSError as error:\n"
          "    print('OSError')\n"
          // Unsupported options are rejected rather than ignored, since a preexec_fn that
          // silently did not run is worse than a child that failed to start.
          "try:\n"
          "    subprocess.run(['toybox', 'true'], preexec_fn=lambda: None)\n"
          "    print('accepted')\n"
          "except NotImplementedError:\n"
          "    print('refused')\n"},
         0,
         "0 from-a-child\n1\nTrue True\nthrough-a-pipe\nTrue 300000\nchecked\nOSError\n"
         "refused\n");

  // Local sockets and epoll, which ports/python/pyconfig.h enables: socketpair is the C library's
  // rather than socket.py's loopback fallback, a named socket meets its peer in /tmp, a socket
  // passes through another, and select.epoll is what selectors picks. asyncio runs on both, and
  // ThreadPoolExecutor is its default executor. See services/local-sockets.md.
  expect({"python", "-c",
          "import asyncio, os, select, selectors, socket\n"
          "a, b = socket.socketpair()\n"
          "print(a.family == socket.AF_UNIX)\n"
          "a.sendall(b'paired')\n"
          "print(b.recv(16).decode())\n"
          "path = '/tmp/python-socket'\n"
          "server = socket.socket(socket.AF_UNIX)\n"
          "server.bind(path)\n"
          "server.listen()\n"
          "c = socket.socket(socket.AF_UNIX)\n"
          "c.connect(path)\n"
          "s, _ = server.accept()\n"
          "c.sendall(b'named')\n"
          "print(s.recv(16).decode())\n"
          "os.unlink(path)\n"
          "x, y = socket.socketpair()\n"
          "socket.send_fds(a, [b'f'], [x.fileno()])\n"
          "message, fds, _, _ = socket.recv_fds(b, 1, 1)\n"
          "socket.socket(fileno=fds[0]).sendall(b'passed')\n"
          "print(message.decode(), y.recv(16).decode())\n"
          "print(type(selectors.DefaultSelector()).__name__)\n"
          "e = select.epoll()\n"
          "e.register(y.fileno(), select.EPOLLIN)\n"
          "print(e.poll(0))\n"
          "x.sendall(b'z')\n"
          "print(e.poll(1) == [(y.fileno(), select.EPOLLIN)])\n"
          "async def echo(reader, writer):\n"
          "    writer.write(await reader.read(16))\n"
          "    await writer.drain()\n"
          "    writer.close()\n"
          "async def main():\n"
          "    server = await asyncio.start_unix_server(echo, '/tmp/python-asyncio')\n"
          "    reader, writer = await asyncio.open_unix_connection('/tmp/python-asyncio')\n"
          "    writer.write(b'async')\n"
          "    await writer.drain()\n"
          "    got = await reader.read(16)\n"
          "    writer.close()\n"
          "    server.close()\n"
          "    await server.wait_closed()\n"
          "    n = await asyncio.get_running_loop().run_in_executor(None, lambda: 6 * 7)\n"
          "    return got.decode(), n\n"
          "print(*asyncio.run(asyncio.wait_for(main(), 30)))\n"},
         0, "True\npaired\nnamed\nf passed\nEpollSelector\n[]\nTrue\nasync 42\n");

  // The modules over system libraries: zlib and gzip, hashlib's OpenSSL constructors (whose type is
  // _hashlib's HASH rather than a HACL* fallback's), and ssl's library.
  expect({"python", "-c",
          "import gzip, hashlib, ssl, zlib\n"
          "data = b'compressible ' * 1000\n"
          "packed = zlib.compress(data)\n"
          "print(len(packed) < 200, zlib.decompress(packed) == data,\n"
          "      gzip.decompress(gzip.compress(data)) == data)\n"
          "print(hashlib.sha256(b'abc').hexdigest()[:16], type(hashlib.sha256()).__name__,\n"
          "      hashlib.pbkdf2_hmac('sha256', b'pw', b'salt', 1).hex()[:8])\n"
          "print(' '.join(ssl.OPENSSL_VERSION.split()[:2]))\n"},
         0, "True True True\nba7816bf8f01cfea HASH 6f4ad8c7\nOpenSSL 3.5.9\n");

  // With a network attached: a socket to the host's echo server, and HTTP and HTTPS through
  // urllib to the fixtures, the latter verified by ssl's default context against the system trust
  // store, which must refuse the certificate for another name.
  auto echo = desktop::base::commandLineOption("netecho");
  auto http = desktop::base::commandLineOption("nethttp");
  auto https = desktop::base::commandLineOption("nethttps");
  if (echo && !echo->empty() && http && !http->empty() && https && !https->empty()) {
    expect({"python", "-c",
            "import socket, ssl, urllib.request\n"
            "with socket.create_connection(('10.0.2.2', " +
                *echo +
                ")) as s:\n"
                "    s.sendall(b'echoed')\n"
                "    print(s.recv(16).decode())\n"
                "for scheme, port in (('http', " +
                *http + "), ('https', " + *https +
                ")):\n"
                "    url = f'{scheme}://10.0.2.2:{port}/hello'\n"
                "    print(urllib.request.urlopen(url, timeout=30).read().decode().strip())\n"
                "context = ssl.create_default_context()\n"
                "try:\n"
                "    with socket.create_connection(('10.0.2.2', " +
                *https +
                ")) as s:\n"
                "        context.wrap_socket(s, server_hostname='wrong.test')\n"
                "    print('accepted')\n"
                "except ssl.SSLCertVerificationError:\n"
                "    print('refused')\n"},
           0, "echoed\nhello from the fixture\nhello from the fixture\nrefused\n");
  }
  return failures;
}

// The statistics utilities, run as a shell would run them.
//
// runToybox launches whatever argv[0] names in /Desktop/Apps, so it launches these as readily as
// toybox commands. This covers what the host test cannot: that each program links, starts, reaches
// the service and prints what was asked. Output is not compared exactly, since the figures come
// from a running machine, so the checks target the stable parts.
// The network utilities, run after useNetwork has seen the lease: net's summary, ping and lookup,
// and the counters sysctl reads through the Stats service. Failures are logged rather than
// debugf'd, as in usePython, so a headless run says which.
// What the C library provides in place of fork and /etc: posix_spawn() over the Loader, with its
// file actions translated into the child's three streams, and the one-user database. See
// library/base/mlibc/spawn.cpp and users.cpp. useDevices covers /dev.
static int usePosixAdditions() {
  int failures = 0;

  // Runs toybox with the given arguments under the given actions, and returns what reached the
  // pipe end the actions are given, or an empty string with `code` -1 if spawning failed.
  auto run = [&](std::vector<const char *> arguments,
                 const std::function<void(posix_spawn_file_actions_t &, int)> &arrange, int &code) {
    code = -1;
    int ends[2];
    if (pipe(ends)) {
      desktop::base::logError("posix_spawn: no pipe (%d).", errno);
      ++failures;
      return std::string();
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    arrange(actions, ends[1]);
    arguments.push_back(nullptr);
    char *environment[] = {const_cast<char *>("PATH=/Desktop/Apps"), nullptr};
    pid_t child = -1;
    int error = posix_spawnp(&child, arguments.front(), &actions, nullptr,
                             const_cast<char *const *>(arguments.data()), environment);
    posix_spawn_file_actions_destroy(&actions);
    close(ends[1]);

    std::string output;
    if (!error) {
      char buffer[256];
      ssize_t got;
      while ((got = read(ends[0], buffer, sizeof(buffer))) > 0) {
        output.append(buffer, static_cast<size_t>(got));
      }
      int status = 0;
      if ((waitpid(child, &status, 0) == child) && WIFEXITED(status)) {
        code = WEXITSTATUS(status);
      }
    } else {
      desktop::base::logError("posix_spawnp %s failed with %d.", arguments[1], error);
      ++failures;
    }
    close(ends[0]);
    return output;
  };

  int code = -1;
  auto output = run(
      {"toybox", "echo", "spawned"},
      [](posix_spawn_file_actions_t &actions, int into) {
        posix_spawn_file_actions_adddup2(&actions, into, 1);
        posix_spawn_file_actions_addclose(&actions, into);
      },
      code);
  if (code != 0 || output != "spawned\n") {
    desktop::base::logError("posix_spawn echo exited %d with \"%s\".", code, output.c_str());
    ++failures;
  }

  // In order: standard output becomes the pipe, then standard error becomes standard output, so
  // the complaint arrives in the pipe too (2>&1).
  output = run(
      {"toybox", "ls", "/Desktop/Nowhere"},
      [](posix_spawn_file_actions_t &actions, int into) {
        posix_spawn_file_actions_adddup2(&actions, into, 1);
        posix_spawn_file_actions_adddup2(&actions, 1, 2);
      },
      code);
  if (code == 0 || output.find("Nowhere") == std::string::npos) {
    desktop::base::logError("posix_spawn ls exited %d with \"%s\".", code, output.c_str());
    ++failures;
  }

  // The child starts where this process is, or where chdir actions take it, each relative one from
  // the one before; a relative program path is found from there.
  auto where = [&](std::vector<const char *> arguments, std::vector<const char *> directories) {
    return run(
        std::move(arguments),
        [&](posix_spawn_file_actions_t &actions, int into) {
          for (const auto *directory : directories) {
            posix_spawn_file_actions_addchdir(&actions, directory);
          }
          posix_spawn_file_actions_adddup2(&actions, into, 1);
        },
        code);
  };
  char current[PATH_MAX];
  if (getcwd(current, sizeof(current))) {
    output = where({"toybox", "pwd"}, {});
    if (code != 0 || output != std::string(current) + "\n") {
      desktop::base::logError("posix_spawn pwd in %s exited %d with \"%s\".", current, code,
                              output.c_str());
      ++failures;
    }
  }
  output = where({"toybox", "pwd"}, {"/Desktop", "Apps"});
  if (code != 0 || output != "/Desktop/Apps\n") {
    desktop::base::logError("posix_spawn pwd after chdir exited %d with \"%s\".", code,
                            output.c_str());
    ++failures;
  }
  output = where({"./Apps/toybox", "pwd"}, {"/Desktop"});
  if (code != 0 || output != "/Desktop\n") {
    desktop::base::logError("posix_spawn ./Apps/toybox from /Desktop exited %d with \"%s\".", code,
                            output.c_str());
    ++failures;
  }
  {
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addchdir(&actions, "/Desktop/Nowhere");
    const char *arguments[] = {"toybox", "true", nullptr};
    pid_t child = -1;
    int error = posix_spawnp(&child, "toybox", &actions, nullptr,
                             const_cast<char *const *>(arguments), nullptr);
    posix_spawn_file_actions_destroy(&actions);
    if (error != ENOENT) {
      desktop::base::logError("posix_spawn into a missing directory returned %d, not ENOENT.",
                              error);
      ++failures;
    }
  }

  // A program's mode says it can be run, as access(X_OK) does, so a PATH search by mode finds it.
  struct stat program{};
  if (stat("/Desktop/Apps/toybox", &program) || !S_ISREG(program.st_mode) ||
      !(program.st_mode & S_IXUSR) || access("/Desktop/Apps/toybox", X_OK)) {
    desktop::base::logError("toybox's mode is %o, not executable.",
                            static_cast<unsigned>(program.st_mode));
    ++failures;
  }

  // An action a child's three streams cannot express is refused rather than ignored.
  {
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 1, "/Desktop/Test/Sectors.txt", O_RDONLY, 0);
    const char *arguments[] = {"toybox", "true", nullptr};
    pid_t child = -1;
    int error = posix_spawnp(&child, "toybox", &actions, nullptr,
                             const_cast<char *const *>(arguments), nullptr);
    posix_spawn_file_actions_destroy(&actions);
    if (error != ENOTSUP) {
      desktop::base::logError("posix_spawn with an open action returned %d, not ENOTSUP.", error);
      ++failures;
    }
  }

  const auto *user = getpwuid(getuid());
  if (!user || strcmp(user->pw_name, "user") || strcmp(user->pw_dir, "/Home") ||
      user->pw_uid != 0) {
    desktop::base::logError("getpwuid(%u) found %s.", static_cast<unsigned>(getuid()),
                            user ? user->pw_name : "nobody");
    ++failures;
  }
  if (const auto *named = getpwnam("user"); !named || named->pw_uid != getuid()) {
    desktop::base::logError("getpwnam(\"user\") did not find the user.");
    ++failures;
  }
  if (getpwnam("root")) {
    desktop::base::logError("getpwnam(\"root\") found a second user.");
    ++failures;
  }
  if (const auto *group = getgrgid(getgid()); !group || strcmp(group->gr_name, "user")) {
    desktop::base::logError("getgrgid(%u) found no group.", static_cast<unsigned>(getgid()));
    ++failures;
  }
  return failures;
}

static int useNetworkUtilities() {
  int failures = 0;
  long code = 0;
  auto required = desktop::base::commandLineOption("nettest") == "required";

  auto expect = [&](const std::vector<std::string> &command, long wanted,
                    std::initializer_list<const char *> parts) {
    code = -1;
    auto output = runToybox(command, code, failures);
    if (code != wanted) {
      desktop::base::logError("%s exited %ld, wanted %ld: %s", command.front().c_str(), code,
                              wanted, output.c_str());
      ++failures;
    }

    for (const auto *part : parts) {
      if (output.find(part) == std::string::npos) {
        desktop::base::logError("%s printed no \"%s\": %s", command.front().c_str(), part,
                                output.c_str());
        ++failures;
      }
    }

    return output;
  };

  expect({"net"}, 0, {"loopback", "127.0.0.1/8  loopback", "Routes", "DNS servers"});
  expect({"net", "ping", "127.0.0.1", "-c", "1"}, 0, {"1 sent, 1 answered"});
  expect({"net", "--bogus"}, 1, {"usage"});
  expect({"net", "ping", "bad..name"}, 1, {"not a host name"});
  expect({"net", "lookup", "localhost"}, 0, {"127.0.0.1", "::1"});
  expect({"net", "lookup", "127.0.0.1"}, 0, {"localhost"});
  expect({"net", "ping", "192.0.2.1", "-c", "1"}, 1, {"1 sent, 0 answered"});
  expect({"net", "connect", "127.0.0.1"}, 1, {"usage"});
  expect({"net", "connect", "127.0.0.1", "9"}, 1, {"could not connect to 127.0.0.1 port 9"});

  // useNetwork pinged, so ICMP has sent something.
  auto sent = expect({"sysctl", "-n", "net.icmp.sent"}, 0, {});
  if (strtoull(sent.c_str(), nullptr, 10) == 0) {
    desktop::base::logError("sysctl reported no ICMP sent: %s", sent.c_str());
    ++failures;
  }

  if (required) {
    // Which ethernet device QEMU's network is depends on the machine's enumeration order: test runs
    // also attach the simulated radio's uplink, which the network service leaves alone.
    expect({"net"}, 0, {"ethernet/", "10.0.2.15/24  dhcp", "0.0.0.0/0  via 10.0.2.2", "10.0.2.3"});
    expect({"sysctl", "-n", "net.interface.0.name"}, 0, {"ethernet/"});

    // Through the host's echo server, with input from a pipe: what is sent comes back, and the
    // end of input half-closes the connection, which is what ends the server's side and then net.
    if (auto echo = desktop::base::commandLineOption("netecho"); echo && !echo->empty()) {
      expect({"zsh", "-fc", "toybox echo connect-echo | net connect 10.0.2.2 " + *echo}, 0,
             {"Connected to 10.0.2.2 port", "connect-echo", "The other end closed"});
    }
    auto received = expect({"sysctl", "-n", "net.interface.0.received.frames"}, 0, {});
    if (strtoull(received.c_str(), nullptr, 10) == 0) {
      desktop::base::logError("sysctl reported no frames received: %s", received.c_str());
      ++failures;
    }
  }

  return failures;
}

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

  // The shutdown command, asked for its usage rather than run. Running it ends the run and is
  // checked from outside; see services/power.md. This checks that the program is installed, starts
  // and parses its arguments, which the real shutdown cannot report.
  expect({"shutdown", "--help"}, 0, {"usage: shutdown", "--reboot", "--halt"});

  expect(
      {"free"}, 0,
      {"total", "used", "free", "cached", "memory:", "kernel:", "heap:", "reserved:", "pressure:"});
  expect({"uptime"}, 0, {"up ", "processor", "cpu "});

  // TestSuite is running this, so ps must see it, and Vfs is running since the program was loaded
  // from a volume.
  expect({"ps"}, 0, {"PID", "STATE", "OWNED", "NAME", "TestSuite", "Vfs"});

  // The kernel is hidden by default; -a shows it.
  auto plain = expect({"ps"}, 0, {});
  auto all = expect({"ps", "-a"}, 0, {"Kernel"});
  failures += contains(plain, "Kernel");
  failures += all.size() <= plain.size();

  // The kernel, identity zero and so listed first, reports the memory it holds rather than none.
  expect({"sysctl", "process.0.name"}, 0, {"process.0.name = Kernel"});
  auto kernelOwned = expect({"sysctl", "-n", "process.0.owned"}, 0, {});
  failures += kernelOwned.empty() || (kernelOwned == "0\n");

  // One named value, and the same value bare. The bare form is what scripts read, so it must be
  // only the number.
  auto named = expect({"sysctl", "memory.pagesize"}, 0, {"memory.pagesize = 4096"});
  failures += named != "memory.pagesize = 4096\n";

  auto bare = expect({"sysctl", "-n", "memory.pagesize"}, 0, {});
  failures += bare != "4096\n";

  // A prefix prints its subtree and nothing else.
  auto subtree = expect({"sysctl", "memory"}, 0, {"memory.total = ", "memory.free = "});
  failures += contains(subtree, "machine.");
  failures += contains(subtree, "process.");

  // Everything, which must include all three groups.
  expect({"sysctl"}, 0,
         {"memory.total = ", "machine.uptime = ", "cpu.0.idle = ", "process.0.name = "});

  // An unknown name fails rather than printing nothing successfully, which scripts checking exit
  // status rely on.
  expect({"sysctl", "nonsense.thing"}, 1, {});

  // The mount table, relayed from the namespace rather than the kernel.
  expect({"mount"}, 0, {"/Desktop", "type desktopfs", "(ro)"});
  expect({"mount", "-v"}, 0, {"identity ", "read by filesystem.desktopfs"});
  expect({"sysctl", "mount.0.target"}, 0, {"mount.0.target = /"});

  // Devices, and allocator detail.
  expect({"lsdev"}, 0, {"NAME", "CLASS", "DRIVER", "block/0", "driver."});
  // Identifiers every device set has. The PC's hardware set has no virtio devices.
  expect({"lsdev", "-v"}, 0, {"pci:"});
  expect({"lsdev", "block"}, 0, {"block/0"});

  // A class with nothing bound fails rather than printing an empty table, which scripts checking
  // exit status rely on.
  expect({"lsdev", "nonsense"}, 1, {});

  expect({"sysctl", "allocator"}, 0,
         {"allocator.pagesize = 4096",
          "allocator.region.0.free = ", "allocator.region.0.largest = ", "allocator.pool.free = "});

  // The threads of this process, the one identity the suite knows for certain.
  uint64_t id = 0;
  uint64_t parentId = 0;
  processIds(id, parentId);

  auto self = std::to_string(id);
  // "waiting", not "running": the thread ps asks about is the one blocked on the answer.
  expect({"ps", "-t", self}, 0, {"TID", "STATE", "PAGER", "waiting"});

  // An identity nothing has, and a word that is not an identity.
  expect({"ps", "-t", "999999"}, 1, {});
  expect({"ps", "-t", "notanumber"}, 1, {});

  // top into a pipe prints one plain screen, since a redraw loop into a non-terminal would produce
  // a file full of escapes. The check is that no escape appears.
  auto screen =
      expect({"top"}, 0, {"up ", "cpu ", "memory ", "kernel ", "PID", "CPU", "OWNED", "NAME"});
  failures += contains(screen, "\033[");

  expect({"top", "-n", "1"}, 0, {"PID"});

  // Free space, a figure accurate about what it measures but not about what can be written; see
  // services/storage.md and the note in df.
  expect({"df"}, 0, {"MOUNTED ON", "SIZE", "USED", "FREE", "USE%", "/Desktop"});
  expect({"df", "-v"}, 0, {"not the number of"});
  expect({"df", "/Desktop"}, 0, {"/Desktop"});
  expect({"df", "/nowhere"}, 1, {});

  return failures;
}

// The Settings command line, run as a shell would run it.
//
// This covers what the host test cannot: the installed tree. /Desktop/Settings holds a schema per
// domain, fully qualified keys reach the right one, and user writes land under /User/Settings and
// are read back. See library/settings.md.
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
  // naming files. Interior keys such as system.log.tags are listed too.
  auto keys = expect({"Settings", "list"}, 0, {"system.display.scale"});
  std::vector<std::string> listed;
  for (size_t at = 0, end; (end = keys.find('\n', at)) != std::string::npos; at = end + 1) {
    listed.push_back(keys.substr(at, end - at));
  }
  std::sort(listed.begin(), listed.end());

  // system.appearance has dozens of keys, and library/ui/appearance.json is their list, so it is
  // checked by a key from each level of its nesting rather than copied here.
  std::vector<std::string> appearance;
  std::erase_if(listed, [&](const std::string &key) {
    if (!key.starts_with("system.appearance.")) {
      return false;
    }
    appearance.push_back(key);
    return true;
  });
  for (const char *key :
       {"system.appearance.colors", "system.appearance.colors.face",
        "system.appearance.colors.caption", "system.appearance.colors.caption.activeStart",
        "system.appearance.fonts.ui.size"}) {
    if (std::find(appearance.begin(), appearance.end(), key) == appearance.end()) {
      desktop::base::logError("  Settings list printed no %s: %s", key, keys.c_str());
      ++failures;
    }
  }

  // One key from each other installed domain, and an interior one, rather than the whole list,
  // which grows with every setting.
  for (const char *key :
       {"system.boot.userVolume", "system.display.scale", "system.log.level", "system.log.tags"}) {
    if (std::find(listed.begin(), listed.end(), key) == listed.end()) {
      desktop::base::logError("  Settings list printed no %s: %s", key, keys.c_str());
      ++failures;
    }
  }

  // The schema default, the source of the shipped 200% scale.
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

  // The level the build installs (info in the test build), which no file or command may change: the
  // Logger reads it from the boot archive, which nothing written here reaches.
  // An application's domain, whose shipped map entries take their members' defaults.
  exact({"Settings", "get", "apps.terminal.schemes.Classic.foreground"}, "#C8C8C8\n");
  exact({"Settings", "get", "apps.terminal.schemes.Paper.background"}, "#FFFFFF\n");
  exact({"Settings", "get", "system.log.level"}, "info\n");
  expect({"Settings", "describe", "system.log.level"}, 0, {"Read only"});
  expect({"Settings", "set", "system.log.level", "debug"}, 1, {});
  exact({"Settings", "get", "system.log.level"}, "info\n");

  // A key no domain owns, and a key its domain declares nothing for.
  expect({"Settings", "get", "nothing.here"}, 1, {});
  expect({"Settings", "describe", "system.display.nonesuch"}, 1, {});

  // A write outside the schema's range must not reach the file.
  // A named setting is reset, not removed; only map entries are.
  expect({"Settings", "remove", "system.display.scale"}, 1, {});
  expect({"Settings", "set", "system.display.scale", "9.0"}, 1, {});
  exact({"Settings", "get", "system.display.scale"}, "2\n");

  // A write inside it must, and must persist into the next process.
  expect({"Settings", "set", "system.display.scale", "1.5"}, 0, {});
  exact({"Settings", "get", "system.display.scale"}, "1.5\n");

  // Reset removes the user layer, falling back to the schema default. Left reset deliberately: the
  // user volume keeps writes across runs, so a test that set a scale and stopped would affect every
  // later boot.
  expect({"Settings", "reset", "system.display.scale"}, 0, {});
  exact({"Settings", "get", "system.display.scale"}, "2\n");

  return failures;
}

// A store following its user file. Writing the file directly, changing it with the Settings command
// from another process, and removing it all reach the store's subscribers; a file that fails to
// load is reported and changes nothing. Starts with neither the file nor, unless another domain
// uses it, its directory. See library/settings.md.
static desktop::base::Task settingsCaller(desktop::base::Executor &executor, int &failures) {
  const std::string file = "/User/Settings/System/Display.json";
  (void)std::remove(file.c_str());
  (void)::rmdir("/User/Settings/System");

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
    timer.setAfter(std::chrono::microseconds(microseconds));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    co_return true;
  };

  // Waits for the count to reach `wanted`, then briefly longer to check it goes no further.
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

  ::mkdir("/User/Settings", 0700);
  ::mkdir("/User/Settings/System", 0700);
  write("{\"scale\": 1.5}\n");
  (void)co_await expect({1.5}, 0, "writing the user file");

  long code = -1;
  (void)runToybox({"Settings", "set", "system.display.scale", "1.25"}, code, failures);
  failures += code != 0;
  (void)co_await expect({1.5, 1.25}, 0, "Settings set in another process");

  write("{\"scale\": }\n");
  (void)co_await expect({1.5, 1.25}, 1, "writing a file that does not parse");

  write("{\"scale\": 9.0}\n");
  (void)co_await expect({1.5, 1.25}, 2, "writing a value the schema refuses");

  const auto *kept = store->get("scale");
  if (!kept || !kept->isNumber() || (kept->asNumber() != 1.25)) {
    desktop::base::logError("  a refused file changed the store.");
    ++failures;
  }

  // Left removed, as useSettingsCommand leaves it: the user volume keeps writes across boots.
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

// Fonts on the user volume, through the font manager drawing::installedFonts() is: a font there is
// found, its family and style hide the system's copy rather than adding to it, the system's copy is
// found again once it is removed, and a family that is not installed falls back to the default.
// Each check makes a manager of its own, since installedFonts() reads the directories once. Leaves
// no font files behind, since the user volume keeps writes across boots. See
// library/drawing/README.md#text.
static int useUserFonts() {
  debugf("User fonts:\n");
  int failures = 0;

  auto readFile = [](const char *path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  auto writeFile = [](const char *path, const std::string &bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return bool(out.flush());
  };
  auto styles = [](const std::vector<std::string> &directories, const char *family) {
    return desktop::skia::makeFontManager(directories)->matchFamily(family)->count();
  };

  // Noto Sans stands in for a user's font, under a file name of its own.
  const auto noto = readFile("/Desktop/Fonts/NotoSans-Regular.ttf");
  constexpr const char *kCopy = "/User/Fonts/TestUserCopy.ttf";
  if (noto.empty()) {
    debugf("  the system fonts could not be read.\n");
    return 1;
  }

  ::mkdir("/User/Fonts", 0755);
  if (!writeFile(kCopy, noto)) {
    debugf("  writing a font to /User/Fonts said errno %d.\n", errno);
    (void)std::remove(kCopy);
    return 1;
  }

  if (styles({"/User/Fonts"}, "Noto Sans") != 1) {
    debugf("  a font on the user volume was not found.\n");
    ++failures;
  }
  const auto system = styles({"/Desktop/Fonts"}, "Noto Sans");
  if (styles({"/User/Fonts", "/Desktop/Fonts"}, "Noto Sans") != system) {
    debugf("  a user font did not replace the system's of its family and style.\n");
    ++failures;
  }

  (void)std::remove(kCopy);
  if (styles({"/User/Fonts", "/Desktop/Fonts"}, "Noto Sans") != system) {
    debugf("  the system font did not come back when the user's was removed.\n");
    ++failures;
  }
  (void)::rmdir("/User/Fonts");

  auto missing = desktop::ui::Appearance{}.ui;
  missing.family = "Not Installed";
  if (desktop::ui::installedFamily(missing, desktop::ui::Appearance{}.ui) != "Noto Sans") {
    debugf("  a family that is not installed did not fall back to the default.\n");
    ++failures;
  }
  if (desktop::drawing::Text::open("../Fonts/NotoSans-Regular", false, 12)) {
    debugf("  a path opened as a family.\n");
    ++failures;
  }

  return failures;
}

// Application bundles on the user volume. The same BundleFixture image is installed in the system
// and in two bundles, and exits with what its libbundlefixture.so answers: 1 from the system's
// copy, 42 from the copy in the BundleFixture bundle. So the exit code says which bundle the Loader
// chose for a bare name, and which libraries it bound. Every program here is built with the SDK
// (apps/testsuite/sdk), so this also shows that what the SDK builds runs. See library/sdk.md.
static int useBundles() {
  int failures = 0;

  auto expect = [&](const std::vector<std::string> &command, long wanted, const char *what) {
    long code = -1;
    const auto output = runToybox(command, code, failures);
    if (code != wanted) {
      desktop::base::logError("  %s: %s exited %ld, wanted %ld.", what, command[0].c_str(), code,
                              wanted);
      if (!output.empty()) {
        desktop::base::logError("  %s output: %s", command[0].c_str(), output.c_str());
      }
      ++failures;
    }
  };

  expect({"BundleFixture"}, 42, "a bare name prefers the user volume's bundle and its library");
  expect({"/User/Apps/BundleFixture/BundleFixture"}, 42, "a bundle launched by path");
  expect({"/Desktop/Apps/BundleFixture"}, 1, "a system program never sees a bundle's library");
  expect({"BundleBare"}, 1, "a bundle with no Libraries directory binds the system's");
  expect({"UiFixture"}, 0, "a bundle built with the SDK against libui and Skia");
  expect({"PngFixture"}, 0, "installed libpng and zlib through the SDK");
  expect({"JpegFixture"}, 0, "installed libjpeg and TurboJPEG through the SDK");

  // A bundle's own settings domain, from the schema beside its program: its default, then what the
  // user file says, written through the Settings command. Reset first and last, since the volume
  // keeps writes.
  expect({"Settings", "reset", "apps.settingsFixture.answer"}, 0, "resetting a bundle's setting");
  expect({"SettingsFixture"}, 7, "a bundle reads the default its own schema declares");
  expect({"Settings", "set", "apps.settingsFixture.answer", "42"}, 0, "setting a bundle's setting");
  expect({"SettingsFixture"}, 42, "a bundle reads its setting from the user file");
  expect({"Settings", "set", "apps.settingsFixture.answer", "100"}, 1,
         "a bundle's schema refusing a value");
  expect({"Settings", "reset", "apps.settingsFixture.answer"}, 0, "resetting a bundle's setting");
  expect({"SettingsFixture"}, 7, "a bundle's setting put back");

  // Bundle libraries are read at each launch, not kept: replacing the bundle's copy with the
  // system's changes the next launch's answer. Put back afterwards, since the volume keeps writes.
  constexpr const char *kBundled = "/User/Apps/BundleFixture/Libraries/libbundlefixture.so";
  auto read = [](const char *path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  auto write = [](const char *path, const std::string &bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return bool(out.flush());
  };

  const auto bundled = read(kBundled);
  const auto system = read("/Desktop/Libraries/libbundlefixture.so");
  if (bundled.empty() || system.empty() || !write(kBundled, system)) {
    desktop::base::logError("  the bundle's library could not be replaced.");
    return failures + 1;
  }
  expect({"BundleFixture"}, 1, "a replaced bundle library is read again");
  if (!write(kBundled, bundled)) {
    desktop::base::logError("  the bundle's library could not be put back.");
    ++failures;
  }
  expect({"BundleFixture"}, 42, "the bundle's library put back");

  return failures;
}

// Ends a run that has stopped waiting for the keyboard.
//
// A pager that cannot reach the terminal reads end of file instead of a keypress, and upstream's
// more responds by redrawing its prompt rather than stopping, a redraw loop as fast as the channel
// allows. Nothing scripted here draws a megabyte, so the capture size detects the problem, and
// ending the run makes the suite fail with what was drawn instead of hanging until the boot is
// killed.
static desktop::base::Task watchTerminalRun(desktop::base::Executor &executor,
                                            const TerminalStream &terminal,
                                            desktop::ProcessHandle child) {
  constexpr size_t kRunaway = 1u << 20;

  auto timer = desktop::base::Timer::create();
  while (terminal.captured().size() < kRunaway) {
    timer.setAfter(std::chrono::microseconds(250000));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
  }

  (void)desktop::base::processTerminate(child, 141);
}

// Runs a toybox command with a terminal on both sides. The same service backs both channels, as the
// terminal's keyboard and screen are one terminal reached through separate handles. `typed` is the
// scripted keyboard input, and the result is what was drawn.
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
  const std::string temporaryDirectory = "TMPDIR=" + onTestData("/toys");
  environment.set(2, temporaryDirectory.c_str());
  request.handles.standardIn = desktop::base::Channel(input);
  request.handles.standardOut = desktop::base::Channel(output);

  desktop::ChannelHandle errors;
  if (desktop::base::handleDuplicate(output, desktop::ChannelRights::kAll, &errors) ==
      desktop::SystemCallError::kSuccess) {
    request.handles.standardError = desktop::base::Channel(errors);
  }

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching interactive toybox failed with %ld.\n",
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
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
  desktop::base::Channel channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    ++failures;
    return {};
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    ++failures;
    return {};
  }

  TerminalStream terminal(executor, std::move(typed));
  auto input = desktop::base::Channel::create();
  auto output = desktop::base::Channel::create();
  desktop::rpc::Stream::Server inputServer(executor, std::move(input.first), terminal);
  desktop::rpc::Stream::Server outputServer(executor, std::move(output.first), terminal);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(toyboxTerminalLauncher(executor, loader, input.second.release(),
                                        output.second.release(), command, code, failures));
  executor.run();
  transport.close();
  return terminal.captured();
}

// A standard stream set O_NONBLOCK fails a read with EAGAIN when its readiness says nothing is
// buffered, as Quake3e's console expects; see services/files.md. The child does the checking.
static int useNonblockingStream() {
  int failures = 0;
  long code = -1;
  runToyboxTerminal({"TestSuite", "--nonblocking-stream"}, "ab", code, failures);
  if (code != 0) {
    desktop::base::logError("The nonblocking stream child reported %ld failures.", code);
    ++failures;
  }
  return failures;
}

// Runs a toybox command as a shell pipeline does: standard input from something that is not a
// terminal, and the terminal on the other two descriptors.
//
// This tests /dev/tty. `command | more` gives the pager a pipe on descriptor zero, so the keyboard
// it opens its controlling terminal to read is the same stream it prints to.
static std::string runToyboxPiped(const std::vector<std::string> &command, std::string piped,
                                  std::string typed, long &code, int &failures) {
  desktop::base::Channel channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    ++failures;
    return {};
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    ++failures;
    return {};
  }

  CannedStream piping(std::move(piped));
  TerminalStream terminal(executor, std::move(typed));
  auto input = desktop::base::Channel::create();
  auto output = desktop::base::Channel::create();
  desktop::rpc::Stream::Server inputServer(executor, std::move(input.first), piping);
  desktop::rpc::Stream::Server outputServer(executor, std::move(output.first), terminal);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(toyboxTerminalLauncher(executor, loader, input.second.release(),
                                        output.second.release(), command, code, failures,
                                        &terminal));
  executor.run();
  transport.close();
  return terminal.captured();
}

// The toybox port. Each command is chosen as the only test of some part of the system, not for the
// command itself; see ports/toybox/README.md.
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
      {"cat", {"toybox", "cat", "/Desktop/Settings/System/Log.schema.json"}, "\"level\"", 0},

      // Listing a directory, walking the namespace a component at a time.
      {"ls", {"toybox", "ls", "/Desktop/Apps"}, "toybox", 0},

      // Tests the links. No "toybox" prefix: the Loader is asked for /Desktop/Apps/ls, follows the
      // link to the multicall binary, and the binary runs ls because that is the name it was
      // started under.
      {"ls under its own name", {"ls", "/Desktop/Apps"}, "whoami", 0},

      // Tests openat(). find walks with lib/dirtree.c, which opens each directory relative to its
      // parent's descriptor and fstatat()s each entry against it, which needs the Openat sysdep and
      // fsfd_target::fd_path.
      {"find",
       {"toybox", "find", "/Desktop/Settings"},
       "/Desktop/Settings/System/Log.schema.json",
       0},

      // Tests starting a child: find's -exec goes through the port's xpopen_setup, which asks
      // posix_spawn for a toybox builtin by its name, and the child prints to the stream find was
      // given.
      {"find -exec",
       {"toybox", "find", "/Desktop/Settings", "-name", "Log.schema.json", "-exec", "echo", "found",
        "{}", ";"},
       "found /Desktop/Settings/System/Log.schema.json",
       0},

      // Tests the Sleep sysdep. mlibc has no ENOSYS fallback for it: without the sysdep,
      // nanosleep() reaches __ensure() and kills the process.
      {"sleep", {"toybox", "sleep", "0.05"}, "", 0},

      // An exit status, which a shell reads from $?.
      {"false", {"toybox", "false"}, "", 1},

      // Tests writing: a command that creates a file, one that reads it back, and one that removes
      // it, and the same commands refused on /Desktop, the system install, which is mounted
      // read-only.
      {"mkdir", {"toybox", "mkdir", onTestData("/toys")}, "", 0},
      {"cp",
       {"toybox", "cp", "/Desktop/Settings/System/Log.schema.json", onTestData("/toys/copied")},
       "",
       0},
      {"cp preserving an empty xattr set",
       {"toybox", "cp", "--preserve=xattr", "/Desktop/Settings/System/Log.schema.json",
        onTestData("/toys/preserved")},
       "",
       0},
      {"recursive cp",
       {"toybox", "cp", "-r", "/Desktop/Settings", onTestData("/toys/configuration")},
       "",
       0},
      {"mv", {"toybox", "mv", onTestData("/toys/copied"), onTestData("/toys/moved")}, "", 0},
      {"mkdir for cross-directory mv", {"toybox", "mkdir", onTestData("/toys/below")}, "", 0},
      {"cross-directory mv",
       {"toybox", "mv", onTestData("/toys/moved"), onTestData("/toys/below/moved")},
       "",
       0},
      {"install",
       {"toybox", "install", "/Desktop/Settings/System/Log.schema.json",
        onTestData("/toys/installed")},
       "",
       0},
      {"install directory", {"toybox", "install", "-d", onTestData("/toys/installed-dir")}, "", 0},
      {"touch", {"toybox", "touch", "-d", "@946684802", onTestData("/toys/touched")}, "", 0},
      {"touch timestamp",
       {"toybox", "stat", "-c", "%Y", onTestData("/toys/touched")},
       "946684802",
       0},
      {"cp preserved timestamp",
       {"toybox", "cp", "-p", onTestData("/toys/touched"), onTestData("/toys/cp-time")},
       "",
       0},
      {"cp timestamp", {"toybox", "stat", "-c", "%Y", onTestData("/toys/cp-time")}, "946684802", 0},
      {"install preserved timestamp",
       {"toybox", "install", "-p", onTestData("/toys/touched"), onTestData("/toys/install-time")},
       "",
       0},
      {"install timestamp",
       {"toybox", "stat", "-c", "%Y", onTestData("/toys/install-time")},
       "946684802",
       0},
      {"readlink", {"toybox", "readlink", "/Desktop/Test/Relative.txt"}, "Sectors.txt", 0},
      {"ln -s", {"toybox", "ln", "-s", "touched", onTestData("/toys/linked")}, "", 0},

      // -f makes the link under a temporary name and renames it over the old one.
      {"ln -sf", {"toybox", "ln", "-sf", "cp-time", onTestData("/toys/linked")}, "", 0},
      {"readlink after ln -sf", {"toybox", "readlink", onTestData("/toys/linked")}, "cp-time", 0},
      {"stat through ln -sf",
       {"toybox", "stat", "-L", "-c", "%Y", onTestData("/toys/linked")},
       "946684802",
       0},
      {"dd",
       {"toybox", "dd", "if=/Desktop/Test/Sectors.txt", "of=" + onTestData("/toys/dd.out"),
        "bs=512", "count=2", "status=none"},
       "",
       0},
      {"dd size", {"toybox", "stat", "-c", "%s", onTestData("/toys/dd.out")}, "1024", 0},
      {"split",
       {"toybox", "split", "-b", "512", onTestData("/toys/dd.out"), onTestData("/toys/part")},
       "",
       0},
      {"split output", {"toybox", "ls", onTestData("/toys")}, "partab", 0},
      {"shuf", {"toybox", "shuf", "-e", "-n", "1", "alpha", "beta"}, "", 0},
      {"truncate", {"toybox", "truncate", "-s", "40", onTestData("/toys/made")}, "", 0},
      {"ls after truncate", {"toybox", "ls", onTestData("/toys")}, "made", 0},
      {"stat", {"toybox", "stat", "-c", "%s", onTestData("/toys/made")}, "40", 0},
      {"rm", {"toybox", "rm", onTestData("/toys/made")}, "", 0},
      {"rm copied trees",
       {"toybox", "rm", "-rf", onTestData("/toys/linked"), onTestData("/toys/preserved"),
        onTestData("/toys/configuration"), onTestData("/toys/below"), onTestData("/toys/installed"),
        onTestData("/toys/installed-dir"), onTestData("/toys/dd.out"), onTestData("/toys/partaa"),
        onTestData("/toys/partab"), onTestData("/toys/touched"), onTestData("/toys/cp-time"),
        onTestData("/toys/install-time")},
       "",
       0},
      {"rmdir", {"toybox", "rmdir", onTestData("/toys")}, "", 0},

      // Refused where nothing may be written, which checks that /Desktop really is read-only.
      {"mkdir on the system volume", {"toybox", "mkdir", "/Desktop/nothing"}, "", 1},
      {"truncate on the system volume",
       {"toybox", "truncate", "-s", "1", "/Desktop/nothing"},
       "",
       1},
  };

  // Remove anything a previous boot left on the scratch volume, since mkdir on an existing
  // directory fails. The cleanup is allowed to find nothing, so its output is discarded.
  long left = 0;
  int ignored = 0;
  runToybox({"toybox", "rm", "-rf", onTestData("/toys")}, left, ignored);

  // A modification time read from the volume. mkfatimage writes the records, so the date depends on
  // when the image was built, but it cannot be 1980, which is what a zero record decodes to.
  long dated = -1;
  auto listing = runToybox({"toybox", "ls", "-l", "/Desktop/Settings/System/Log.schema.json"},
                           dated, failures);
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

    // logError rather than debugf for failures: debug lines are filtered at the boot log level, and
    // a check that does not say why it failed must be reproduced by hand.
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

  // Commands with dynamic names feed their output into the next check, so they are outside the
  // static expectation table. TMPDIR points at this isolated directory for every toybox launch.
  long dynamicCode = -1;
  auto dynamicRoot = onTestData("/toys");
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

  // The same pager with a pipe, as a shell gives it: `command | more` puts a pipe on descriptor
  // zero, and the keypress to page must come from the terminal it draws on. Reading descriptor zero
  // instead reaches end of file, which more answers by redrawing its prompt forever; the hint line
  // below is what that looks like, so the check is that it is absent.
  auto piped = runToyboxPiped({"toybox", "more"}, pages, "q", dynamicCode, failures);
  if (dynamicCode || (piped.find("page-line-0") == std::string::npos) ||
      (piped.find("--More--") == std::string::npos) ||
      (piped.find("Enter:Next line") != std::string::npos)) {
    desktop::base::logError("toybox more did not reach /dev/tty with a pipe on its input: %.*s",
                            static_cast<int>(piped.size()), piped.data());
    ++failures;
  }

  // One child per argument, each collected by waitpid(-1) before the next starts.
  auto argumentsPath = dynamicRoot + "/arguments.txt";
  if (writeFixture(argumentsPath, "alpha\nbeta\n")) {
    auto shown = runToybox({"toybox", "xargs", "-n", "1", "-a", argumentsPath, "echo", "got"},
                           dynamicCode, failures);
    if (dynamicCode || (shown.find("got alpha\ngot beta\n") == std::string::npos)) {
      desktop::base::logError("toybox xargs did not run echo once per argument (exit %ld): %.*s",
                              dynamicCode, static_cast<int>(shown.size()), shown.data());
      ++failures;
    }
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

// Launches cat with separate input and output streams, then waits until every byte it printed has
// come back. Requested by the link's name rather than through the multicall binary, so argv[0]
// tells toybox which command it is.
static desktop::base::Task stdinLauncher(desktop::base::Executor &executor,
                                         desktop::rpc::Loader::Client &loader,
                                         desktop::ChannelHandle input,
                                         desktop::ChannelHandle output, int &failures) {
  auto request = loader.launchRequest();
  request.setName("cat");
  request.handles.standardIn = desktop::base::Channel(input);
  request.handles.standardOut = desktop::base::Channel(output);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching cat with redirected input failed with %ld.\n",
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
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

// Exercises fd 0 through libc: a program that reads standard input until end and writes it to
// standard output, with both descriptors served by this process. The input is fixed so the test
// never waits for a person; the terminal's real keyboard path can be exercised separately in QEMU.
static int useInputRedirection() {
  debugf("Launching cat with input and output pointed back at this program:\n");

  desktop::base::Channel channel;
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
  desktop::rpc::Stream::Server inputServer(executor, std::move(input.first), canned);
  desktop::rpc::Stream::Server outputServer(executor, std::move(output.first), captured);
  inputServer.start();
  outputServer.start();

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  int failures = 0;
  executor.spawn(
      stdinLauncher(executor, loader, input.second.release(), output.second.release(), failures));
  executor.run();
  transport.close();

  if (captured.captured() != kLine) {
    debugf("  cat returned %llu bytes instead of the expected %llu.\n",
           static_cast<unsigned long long>(captured.captured().size()),
           static_cast<unsigned long long>(strlen(kLine)));
    ++failures;
  }

  return failures;
}

// The text a key types, as the compositor's keymap sends it with each key event, for tests that
// feed a terminal's Input directly. One keymap, as there is one keyboard.
static std::string typedBy(::Key key, ::KeyAction action) {
  static desktop::window::Keymap keymap;
  return keymap.key(static_cast<uint16_t>(key), static_cast<uint8_t>(action));
}

// Exercises the Terminal code that turns key events into echoed canonical lines. It is ordinary
// code, not device code, so every editing rule is deterministic and needs no QEMU input.
static int useTerminalInput() {
  desktop::terminal::Input input;
  int failures = 0;

  auto accept = [&](::Key key, ::KeyAction action, const char *expected) {
    auto echo = input.accept(key, action, typedBy(key, action));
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

  // Move back, blank the cell, move back again. The screen's backspace moves without erasing, as a
  // terminal's does and a line editor expects.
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

  // A large read stops at one canonical line rather than joining the next.
  accept(::Key::X, ::KeyAction::PRESS, "X");
  accept(::Key::ENTER, ::KeyAction::PRESS, "\n");
  accept(::Key::Y, ::KeyAction::PRESS, "Y");
  accept(::Key::ENTER, ::KeyAction::PRESS, "\n");
  if ((input.read(128) != "X\n") || (input.read(128) != "Y\n")) {
    debugf("  one read crossed a canonical line boundary.\n");
    ++failures;
  }

  // Caps Lock off again: the keymap is the keyboard's, and every check after this starts with it
  // off.
  accept(::Key::CAPS_LOCK, ::KeyAction::PRESS, "");

  // Keys needing a cursor do nothing to a line the terminal is editing, nor do ordinary keys held
  // with Control.
  accept(::Key::UP, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS, "");
  accept(::Key::L, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE, "");
  if (input.readable()) {
    debugf("  a key with no line meaning committed a line.\n");
    ++failures;
  }

  // Canonical Ctrl-D commits an unterminated partial line, and on an empty line produces exactly
  // one zero-length read rather than closing the terminal permanently.
  desktop::terminal::Input eof;
  eof.accept(::Key::A, ::KeyAction::PRESS, typedBy(::Key::A, ::KeyAction::PRESS));
  eof.accept(::Key::B, ::KeyAction::PRESS, typedBy(::Key::B, ::KeyAction::PRESS));
  eof.accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS,
             typedBy(::Key::LEFT_CONTROL, ::KeyAction::PRESS));
  eof.accept(::Key::D, ::KeyAction::PRESS, typedBy(::Key::D, ::KeyAction::PRESS));
  eof.accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE,
             typedBy(::Key::LEFT_CONTROL, ::KeyAction::RELEASE));
  if (!eof.readable() || (eof.read(64) != "ab") || eof.readable()) {
    debugf("  canonical Ctrl-D did not commit an unterminated line.\n");
    ++failures;
  }

  eof.accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS,
             typedBy(::Key::LEFT_CONTROL, ::KeyAction::PRESS));
  eof.accept(::Key::D, ::KeyAction::PRESS, typedBy(::Key::D, ::KeyAction::PRESS));
  eof.accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE,
             typedBy(::Key::LEFT_CONTROL, ::KeyAction::RELEASE));
  if (!eof.readable() || !eof.read(64).empty() || eof.readable()) {
    debugf("  canonical Ctrl-D was not a one-shot empty read.\n");
    ++failures;
  }
  eof.accept(::Key::C, ::KeyAction::PRESS, typedBy(::Key::C, ::KeyAction::PRESS));
  eof.accept(::Key::ENTER, ::KeyAction::PRESS, typedBy(::Key::ENTER, ::KeyAction::PRESS));
  if (eof.read(64) != "c\n") {
    debugf("  input did not resume after canonical Ctrl-D.\n");
    ++failures;
  }

  // ISIG Ctrl-C is an event, flushes pending input and echoes visibly in canonical mode.
  desktop::terminal::Input interrupted;
  interrupted.accept(::Key::A, ::KeyAction::PRESS, typedBy(::Key::A, ::KeyAction::PRESS));
  interrupted.accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS,
                     typedBy(::Key::LEFT_CONTROL, ::KeyAction::PRESS));
  if ((interrupted.accept(::Key::C, ::KeyAction::PRESS, typedBy(::Key::C, ::KeyAction::PRESS)) !=
       "^C\n") ||
      !interrupted.takeInterrupt() || interrupted.takeInterrupt() || interrupted.readable()) {
    debugf("  canonical Ctrl-C did not flush input and produce one interrupt event.\n");
    ++failures;
  }
  interrupted.accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE,
                     typedBy(::Key::LEFT_CONTROL, ::KeyAction::RELEASE));

  desktop::terminal::Input bounded;
  for (size_t i = 0; i < desktop::terminal::Input::kMaximumLine - 1; ++i) {
    if (bounded.accept(::Key::A, ::KeyAction::PRESS, typedBy(::Key::A, ::KeyAction::PRESS)) !=
        "a") {
      ++failures;
      break;
    }
  }
  if (!bounded.accept(::Key::A, ::KeyAction::PRESS, typedBy(::Key::A, ::KeyAction::PRESS))
           .empty() ||
      (bounded.accept(::Key::ENTER, ::KeyAction::PRESS,
                      typedBy(::Key::ENTER, ::KeyAction::PRESS)) != "\n") ||
      (bounded.read(desktop::terminal::Input::kMaximumLine).size() !=
       desktop::terminal::Input::kMaximumLine)) {
    debugf("  the canonical line bound was not enforced at %llu bytes.\n",
           static_cast<unsigned long long>(desktop::terminal::Input::kMaximumLine));
    ++failures;
  }

  return failures;
}

// Raw mode: one key at a time, the sequences services/terminal.md defines, and typed input carried
// across a mode change.
static int useTerminalModes() {
  desktop::terminal::Input input;
  int failures = 0;

  auto accept = [&](::Key key, ::KeyAction action, const char *expected) {
    auto echo = input.accept(key, action, typedBy(key, action));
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
    debugf("  a terminal did not start out editing lines.\n");
    ++failures;
  }

  desktop::terminal::Mode raw;
  raw.canonical = false;
  input.setMode(raw);

  // Echoed while echo is on, as a terminal does unless told otherwise.
  accept(::Key::A, ::KeyAction::PRESS, "a");
  if (!input.readable()) {
    debugf("  a key was not readable until Enter, in raw mode.\n");
    ++failures;
  }
  reads("a");

  raw.echo = false;
  input.setMode(raw);
  accept(::Key::B, ::KeyAction::PRESS, "");

  // The arrow key sequences, the main purpose of raw mode.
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

  // Enter is the carriage return a keyboard sends, Backspace is delete, and Control clears the two
  // bits that make a letter printable.
  accept(::Key::ENTER, ::KeyAction::PRESS, "");
  accept(::Key::BACKSPACE, ::KeyAction::PRESS, "");
  accept(::Key::TAB, ::KeyAction::PRESS, "");
  reads("\r\177\t");

  // Function keys as xterm sends them; the keypad's characters, Shift or not, and its Enter.
  accept(::Key::F1, ::KeyAction::PRESS, "");
  accept(::Key::F5, ::KeyAction::PRESS, "");
  accept(::Key::F12, ::KeyAction::PRESS, "");
  reads("\33OP\33[15~\33[24~");
  accept(::Key::KP7, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_SHIFT, ::KeyAction::PRESS, "");
  accept(::Key::KP0, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_SHIFT, ::KeyAction::RELEASE, "");
  accept(::Key::KP_ADD, ::KeyAction::PRESS, "");
  accept(::Key::KP_DECIMAL, ::KeyAction::PRESS, "");
  accept(::Key::KP_ENTER, ::KeyAction::PRESS, "");
  reads("70+.\r");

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

  // Ctrl-Space is NUL, and a zero byte is a byte like any other.
  accept(::Key::LEFT_CONTROL, ::KeyAction::PRESS, "");
  accept(::Key::SPACE, ::KeyAction::PRESS, "");
  accept(::Key::LEFT_CONTROL, ::KeyAction::RELEASE, "");
  if (input.read(64) != std::string(1, '\0')) {
    debugf("  Control and Space did not make a null.\n");
    ++failures;
  }

  // Input typed while the mode changed belongs to this terminal, in both directions.
  desktop::terminal::Input carried;
  carried.accept(::Key::L, ::KeyAction::PRESS, typedBy(::Key::L, ::KeyAction::PRESS));
  carried.accept(::Key::S, ::KeyAction::PRESS, typedBy(::Key::S, ::KeyAction::PRESS));
  carried.accept(::Key::ENTER, ::KeyAction::PRESS, typedBy(::Key::ENTER, ::KeyAction::PRESS));
  carried.accept(::Key::X, ::KeyAction::PRESS, typedBy(::Key::X, ::KeyAction::PRESS));
  carried.setMode(raw);
  if (!carried.readable() || (carried.read(64) != "ls\nx")) {
    debugf("  a line typed ahead did not survive the mode changing to raw.\n");
    ++failures;
  }

  carried.accept(::Key::Y, ::KeyAction::PRESS, typedBy(::Key::Y, ::KeyAction::PRESS));
  carried.accept(::Key::ENTER, ::KeyAction::PRESS, typedBy(::Key::ENTER, ::KeyAction::PRESS));
  carried.accept(::Key::Z, ::KeyAction::PRESS, typedBy(::Key::Z, ::KeyAction::PRESS));
  carried.setMode({});
  if (!carried.readable() || (carried.read(64) != "y\n") || carried.readable()) {
    debugf("  a line typed ahead did not survive the mode changing back.\n");
    ++failures;
  }

  // View shortcuts never become application input, in either discipline. Echo-disabled input
  // still returns to the live view; modifier events and key releases leave the view alone.
  using ViewCommand = desktop::terminal::Input::ViewCommand;
  for (bool canonical : {false, true}) {
    desktop::terminal::Input viewing;
    desktop::terminal::Mode mode;
    mode.canonical = canonical;
    mode.echo = false;
    viewing.setMode(mode);
    auto view = [&](::Key key, ::KeyAction action, ViewCommand command) {
      auto echo = viewing.accept(key, action, typedBy(key, action));
      if (!echo.empty() || viewing.viewCommand() != command) {
        debugf("  scrollback key %u did not produce the expected local action.\n",
               static_cast<unsigned>(key));
        ++failures;
      }
    };
    view(::Key::LEFT_SHIFT, ::KeyAction::PRESS, ViewCommand::kNone);
    view(::Key::PAGE_UP, ::KeyAction::PRESS, ViewCommand::kPageUp);
    view(::Key::PAGE_UP, ::KeyAction::REPEAT, ViewCommand::kPageUp);
    view(::Key::PAGE_UP, ::KeyAction::RELEASE, ViewCommand::kNone);
    view(::Key::PAGE_DOWN, ::KeyAction::PRESS, ViewCommand::kPageDown);
    view(::Key::HOME, ::KeyAction::PRESS, ViewCommand::kOldest);
    view(::Key::END, ::KeyAction::PRESS, ViewCommand::kLive);
    view(::Key::LEFT_SHIFT, ::KeyAction::RELEASE, ViewCommand::kNone);
    if (viewing.readable()) {
      debugf("  scrollback shortcuts queued terminal input.\n");
      ++failures;
    }
    view(::Key::PAGE_UP, ::KeyAction::PRESS, ViewCommand::kLive);
    view(::Key::PAGE_DOWN, ::KeyAction::PRESS, ViewCommand::kLive);
    if (!canonical && viewing.read(64) != "\33[5~\33[6~") {
      debugf("  unmodified page keys did not reach the raw terminal reader.\n");
      ++failures;
    }
    view(::Key::A, ::KeyAction::PRESS, ViewCommand::kLive);
    view(::Key::ENTER, ::KeyAction::PRESS, ViewCommand::kLive);
    if (viewing.read(64) != (canonical ? "a\n" : "a\r")) {
      debugf("  returning to live lost echo-disabled input.\n");
      ++failures;
    }
    view(::Key::RIGHT_SHIFT, ::KeyAction::PRESS, ViewCommand::kNone);
    view(::Key::PAGE_UP, ::KeyAction::PRESS, ViewCommand::kPageUp);
    view(::Key::RIGHT_SHIFT, ::KeyAction::RELEASE, ViewCommand::kNone);
    view(::Key::LEFT_SHIFT, ::KeyAction::PRESS, ViewCommand::kNone);
    viewing.resetKeys();
    view(::Key::PAGE_UP, ::KeyAction::PRESS, ViewCommand::kLive);
  }

  return failures;
}

// A character-cell screen: what an escape sequence means without the pixels. Small enough that
// wrapping and clamping are two or three characters away.
class TextSurface : public desktop::terminal::Surface {
public:
  TextSurface(unsigned columns, unsigned rows)
      : columns_(columns), rows_(rows), cells_(static_cast<size_t>(columns) * rows, ' '),
        foregrounds_(static_cast<size_t>(columns) * rows, kDefaultForeground),
        backgrounds_(static_cast<size_t>(columns) * rows, kDefaultBackground),
        weights_(static_cast<size_t>(columns) * rows, false) {}

  void put(char32_t character) override {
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
    weights_[at] = bold_;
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

  void eraseLine(desktop::terminal::Erase what) override {
    switch (what) {
    case desktop::terminal::Erase::kToEnd:
      blank(y_, x_, columns_);
      return;
    case desktop::terminal::Erase::kToStart:
      blank(y_, 0, x_ + 1);
      return;
    case desktop::terminal::Erase::kAll:
      blank(y_, 0, columns_);
      return;
    }
  }

  void eraseDisplay(desktop::terminal::Erase what) override {
    switch (what) {
    case desktop::terminal::Erase::kToEnd:
      blank(y_, x_, columns_);
      for (auto row = y_ + 1; row < rows_; ++row) {
        blank(row, 0, columns_);
      }
      return;
    case desktop::terminal::Erase::kToStart:
      for (unsigned row = 0; row < y_; ++row) {
        blank(row, 0, columns_);
      }
      blank(y_, 0, x_ + 1);
      return;
    case desktop::terminal::Erase::kAll:
      for (unsigned row = 0; row < rows_; ++row) {
        blank(row, 0, columns_);
      }
      return;
    }
  }

  void setForeground(desktop::terminal::Color color) override { foreground_ = color; }
  void setBackground(desktop::terminal::Color color) override { background_ = color; }
  void resetForeground() override { foreground_ = kDefaultForeground; }
  void resetBackground() override { background_ = kDefaultBackground; }
  void setBold(bool bold) override { bold_ = bold; }
  void setTitle(std::string_view title) override { titles.emplace_back(title); }

  std::vector<std::string> titles;

  std::u32string row(unsigned row) const {
    return std::u32string(cells_.data() + static_cast<size_t>(row) * columns_, columns_);
  }

  unsigned column() const { return x_; }
  unsigned line() const { return y_; }
  desktop::terminal::Color foreground(unsigned row, unsigned column) const {
    return foregrounds_[static_cast<size_t>(row) * columns_ + column];
  }
  desktop::terminal::Color background(unsigned row, unsigned column) const {
    return backgrounds_[static_cast<size_t>(row) * columns_ + column];
  }
  bool bold(unsigned row, unsigned column) const {
    return weights_[static_cast<size_t>(row) * columns_ + column];
  }

private:
  static constexpr desktop::terminal::Color kDefaultForeground{0xc8, 0xc8, 0xc8};
  static constexpr desktop::terminal::Color kDefaultBackground{0x00, 0x00, 0x00};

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
      weights_[at] = bold_;
    }
  }

  unsigned columns_;
  unsigned rows_;
  unsigned x_ = 0;
  unsigned y_ = 0;
  std::vector<char32_t> cells_;
  std::vector<desktop::terminal::Color> foregrounds_;
  std::vector<desktop::terminal::Color> backgrounds_;
  std::vector<bool> weights_;
  desktop::terminal::Color foreground_ = kDefaultForeground;
  desktop::terminal::Color background_ = kDefaultBackground;
  bool bold_ = false;
};

// Escape sequence parsing, the other half of a terminal and the half a line editor writes.
static int useTerminalEscapes() {
  TextSurface surface(8, 3);
  desktop::terminal::Escape escape(surface);
  int failures = 0;

  auto write = [&](const char *text) { escape.write(text, strlen(text)); };

  auto expect = [&](const char *what, const char *first, const char *second, unsigned column,
                    unsigned line) {
    auto ascii = [](std::string_view text) { return std::u32string(text.begin(), text.end()); };
    if ((surface.row(0) != ascii(first)) || (surface.row(1) != ascii(second)) ||
        (surface.column() != column) || (surface.line() != line)) {
      debugf("  %s left unexpected cells or cursor at %u,%u.\n", what, surface.column(),
             surface.line());
      ++failures;
    }
  };

  write("abc");
  expect("plain text", "abc     ", "        ", 3, 0);

  // A parameter, and the default every sequence uses when none is given.
  write("\33[2D");
  write("Z");
  expect("cursor left", "aZc     ", "        ", 2, 0);
  write("\33[D\33[D");
  expect("cursor left twice", "aZc     ", "        ", 0, 0);

  // Past the edge clamps to the edge.
  write("\33[99A");
  write("\33[99D");
  expect("motion off the screen", "aZc     ", "        ", 0, 0);

  // The cursor position: one-based on the wire, zero-based here.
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

  // An unimplemented sequence is consumed whole rather than drawn, as is one with a private marker.
  write("q\33[1;2;3;4mr\33[?25ls\33=t");
  expect("sequences nothing implements", "qrst    ", "        ", 4, 0);

  // The same sequence, split across two writes as a stream may deliver it.
  write("\33[2");
  write(";2Hu");
  expect("a sequence split across writes", "qrst    ", " u      ", 2, 1);

  // The whole screen, as a shell clears it.
  write("\33[2J");
  expect("erase the display", "        ", "        ", 2, 1);

  // Control strings are consumed through BEL or ST, whichever the program uses, as zsh's shell
  // integration sends them around every prompt. A split terminator still ends the string, and an
  // escape that is not ST starts the sequence it begins.
  write("\33[H\33[J\33]1337;RemoteHost=user@host\7a\33]133;A\33\\b\33P1$r\33");
  write("\\c\33_apc\33\\\33^pm\33\\\33Xsos\7d\33]2;title\33[2;1He");
  expect("control strings", "abcd    ", "e       ", 1, 1);

  // A string with no terminator gives up after its 4096-byte limit, counting the `0;`, rather than
  // swallowing what follows.
  write("\33[H\33[J\33]0;");
  write(std::string(4094, ':').c_str());
  write("fg");
  expect("an unterminated control string", "fg      ", "        ", 2, 0);

  auto expectTitle = [&](const char *what, size_t count, std::string_view title) {
    if (surface.titles.size() != count || (count && surface.titles.back() != title)) {
      debugf("  %s did not dispatch the expected title.\n", what);
      ++failures;
    }
  };
  expectTitle("unsupported, interrupted and overlong control strings", 0, "");
  write("\33]0;host;directory\7");
  expectTitle("OSC 0 with BEL and a semicolon in the title", 1, "host;directory");
  write("\33]2;remote \xc3");
  write("\xa9\33");
  expectTitle("OSC split before ST", 1, "host;directory");
  write("\\");
  expectTitle("OSC 2 with split UTF-8 and ST", 2, "remote \xc3\xa9");
  write("\33]2;\7");
  expectTitle("empty title", 3, "");
  write("\33]1;icon\7\33P2;DCS\33\\\33]02;invalid\7\33]2\7");
  write("\33]2;cancel\30\33]0;cancel\32\33]2;bad\nname\7\33]2;bad\177name\7");
  const char nulTitle[] = "\33]2;bad\0name\7";
  escape.write(nulTitle, sizeof(nulTitle) - 1);
  expectTitle("unsupported, malformed, cancelled and control-containing titles", 3, "");
  write("\33]2;");
  auto largestTitle = std::string(4094, 't');
  write(largestTitle.c_str());
  write("\33\\");
  expectTitle("maximum control string", 4, largestTitle);
  write("\33]2;");
  write(largestTitle.c_str());
  write("!\7");
  expectTitle("overlong title must not dispatch a partial title", 4, largestTitle);

  // A control character with no cell is consumed rather than drawn. The bell is the one programs
  // actually send (line editors ring it when completion has nothing to offer), and drawing it would
  // put the font's missing-glyph box in the line.
  write("\33[H\7v\1w\177x\33[K");
  expect("control characters nothing draws", "vwx     ", "        ", 3, 0);

  // The four it does know still move the cursor rather than taking a column.
  write("\33[H\33[Kab\bc\rd");
  expect("the control characters a screen draws with", "dc      ", "        ", 1, 0);

  auto expectColor = [&](const char *what, unsigned row, unsigned column,
                         desktop::terminal::Color foreground, desktop::terminal::Color background) {
    if ((surface.foreground(row, column) != foreground) ||
        (surface.background(row, column) != background)) {
      auto seenForeground = surface.foreground(row, column);
      auto seenBackground = surface.background(row, column);
      debugf("  %s used foreground #%02x%02x%02x (entry %u) and background #%02x%02x%02x "
             "(entry %u).\n",
             what, seenForeground.red, seenForeground.green, seenForeground.blue,
             seenForeground.entry, seenBackground.red, seenBackground.green, seenBackground.blue,
             seenBackground.entry);
      ++failures;
    }
  };

  constexpr desktop::terminal::Color defaultForeground{0xc8, 0xc8, 0xc8};
  constexpr desktop::terminal::Color black{0x00, 0x00, 0x00};
  // The palette's entries are left for the screen's scheme to resolve; the rest are pixels.
  constexpr auto red = desktop::terminal::Color::palette(1);
  constexpr auto brightBlue = desktop::terminal::Color::palette(12);
  constexpr desktop::terminal::Color cube{0xd7, 0x5f, 0xaf};
  constexpr desktop::terminal::Color rgb{0x12, 0x34, 0x56};

  // Basic and bright palette entries with bold. Reset restores colors and weight.
  write("\33[H\33[1;31;104mA\33[0mB");
  expectColor("basic color", 0, 0, red, brightBlue);
  expectColor("color reset", 0, 1, defaultForeground, black);

  // Index 169 is one point in the xterm color cube. Deliver the RGB background across writes, then
  // reset each half independently.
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

  write("\33[H\33[0m\33[38;5;240;1mA\33[22mB\33[1mC\33[mD");
  if (!surface.bold(0, 0) || surface.bold(0, 1) || !surface.bold(0, 2) || surface.bold(0, 3)) {
    debugf("  SGR bold, normal intensity or empty reset left incorrect weights.\n");
    ++failures;
  }
  expectColor("normal intensity preserves indexed color", 0, 1, {88, 88, 88}, black);
  write("\33[1;31mE\33[39mF\33[49mG\33[2");
  write("2mH");
  if (!surface.bold(0, 4) || !surface.bold(0, 5) || !surface.bold(0, 6) || surface.bold(0, 7)) {
    debugf("  Color defaults or split normal-intensity SGR lost the bold state.\n");
    ++failures;
  }
  write("\33[H\33[0;1mA\33[1;0mB");
  if (!surface.bold(0, 0) || surface.bold(0, 1)) {
    debugf("  Combined SGR reset and bold did not follow parameter order.\n");
    ++failures;
  }

  // Weather-style borders, arrows and degrees must each take one cell, irrespective of where a
  // stream write ends. Color escapes surrounding UTF-8 must retain their meaning.
  constexpr std::string_view weather = "\33[38;5;226m┌─┐ → 44°F\33[0m!";
  constexpr std::u32string_view weatherCells = U"┌─┐ → 44°F!";
  for (size_t split = 0; split <= weather.size(); ++split) {
    TextSurface unicode(32, 2);
    desktop::terminal::Escape parser(unicode);
    parser.write(weather.data(), split);
    parser.write(weather.data() + split, weather.size() - split);
    auto expected = std::u32string(weatherCells);
    expected.resize(32, U' ');
    if (unicode.row(0) != expected || unicode.column() != weatherCells.size() ||
        unicode.foreground(0, 0) != desktop::terminal::Color{255, 255, 0} ||
        unicode.foreground(0, 10) != defaultForeground) {
      debugf("  UTF-8 weather text failed at write split %zu.\n", split);
      ++failures;
    }
  }

  // Supplementary-plane scalars work too. A partial character makes no cell until completed.
  TextSurface unicode(32, 2);
  desktop::terminal::Escape parser(unicode);
  parser.write('\xf0');
  parser.write('\x9f');
  if (unicode.column() != 0) {
    debugf("  An incomplete UTF-8 character occupied a cell.\n");
    ++failures;
  }
  parser.write('\x99');
  parser.write('\x82');
  if (unicode.row(0)[0] != U'🙂' || unicode.column() != 1) {
    debugf("  A UTF-8 character delivered byte by byte was not decoded.\n");
    ++failures;
  }

  // Bad text resynchronizes without swallowing ASCII, controls or escape introducers. Validation
  // rejects overlong encodings, surrogates, values above U+10FFFF and stray continuation bytes.
  struct BrokenText {
    std::string_view bytes;
    std::u32string_view cells;
  };
  constexpr BrokenText broken[] = {
      {"\xc3Z", U"�Z"},
      {"\xe2\x94\nZ", U"��"},
      {"\xc3\33[31mZ", U"�Z"},
      {"\xc0\xafZ", U"��Z"},
      {"\xe0\x80\xafZ", U"���Z"},
      {"\xed\xa0\x80Z", U"���Z"},
      {"\xf4\x90\x80\x80Z", U"����Z"},
      {"\x80\xffZ", U"��Z"},
      {"\xe2\xc2\xb0Z", U"�°Z"},
  };
  for (const auto &sample : broken) {
    TextSurface invalid(32, 2);
    desktop::terminal::Escape decoding(invalid);
    for (char byte : sample.bytes) {
      decoding.write(byte);
    }
    auto expected = std::u32string(sample.cells);
    expected.resize(32, U' ');
    if (invalid.row(0) != expected) {
      debugf("  Malformed UTF-8 did not preserve the following text.\n");
      ++failures;
    }
    if (sample.bytes.find('\n') != std::string_view::npos &&
        (invalid.row(1)[0] != U'Z' || invalid.column() != 1 || invalid.line() != 1)) {
      debugf("  Malformed UTF-8 swallowed a newline.\n");
      ++failures;
    }
    if (sample.bytes.find('\33') != std::string_view::npos &&
        (invalid.foreground(0, 0) != defaultForeground || invalid.foreground(0, 1) != red)) {
      debugf("  Malformed UTF-8 swallowed a color escape.\n");
      ++failures;
    }
  }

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
      desktop::SystemRights::kCreateInterrupt | desktop::SystemRights::kGrantIoPorts |
      desktop::SystemRights::kProcessorPower | desktop::SystemRights::kSetClock;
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
         static_cast<int64_t>(desktop::SystemCallError::kAccessDenied));
  expect("duplicate without permission", authorityResults.getDuplicate(),
         static_cast<int64_t>(desktop::SystemCallError::kAccessDenied));
  expect("interrupt with invalid flags", authorityResults.getInterruptInvalid(),
         static_cast<int64_t>(desktop::SystemCallError::kInvalid));
  expect("I/O port grant", authorityResults.getIoPorts(), static_cast<int64_t>(kExpectedIoPorts));
  expect("invalid I/O port range", authorityResults.getIoPortsInvalid(),
         static_cast<int64_t>(desktop::SystemCallError::kInvalid));

  // Idle states, given to processor 0 and taken back. aarch64 has no firmware processor IDs.
  auto idle = co_await testService.idleStatesRequest().send();
  if (!idle.ok()) {
    desktop::base::logError("useServices turn %d: idle states RPC failed with %ld.", turn,
                            static_cast<long>(idle.status()));
    ++failures;
    executor.stop();
    co_return;
  }
  auto idleResults = idle.results();
#ifdef __x86_64__
  expect("idle states starting with a port read", idleResults.getInvalid(),
         static_cast<int64_t>(desktop::SystemCallError::kInvalid));
  expect("idle states for no processor", idleResults.getUnknown(),
         static_cast<int64_t>(desktop::SystemCallError::kNotFound));
  if (idleResults.getInstalled() != static_cast<int64_t>(desktop::SystemCallError::kCanceled)) {
    expect("idle states", idleResults.getInstalled(),
           static_cast<int64_t>(desktop::SystemCallError::kSuccess));
    expect("idle states restored", idleResults.getRestored(),
           static_cast<int64_t>(desktop::SystemCallError::kSuccess));
    if (!idleResults.getEntered()) {
      desktop::base::logError("useServices turn %d: processor 0 never entered its deep state.",
                              turn);
      ++failures;
    }
  }
#else
  expect("idle states", idleResults.getInvalid(),
         static_cast<int64_t>(desktop::SystemCallError::kNoCall));
#endif

  // Performance states, refused before anything is written.
  auto performance = co_await testService.performanceStatesRequest().send();
  if (!performance.ok()) {
    desktop::base::logError("useServices turn %d: performance states RPC failed with %ld.", turn,
                            static_cast<long>(performance.status()));
    ++failures;
    executor.stop();
    co_return;
  }
#ifdef __x86_64__
  expect("performance states on the time stamp counter", performance.results().getInvalidRegister(),
         static_cast<int64_t>(desktop::SystemCallError::kInvalid));
  expect("performance states for no processor", performance.results().getUnknown(),
         static_cast<int64_t>(desktop::SystemCallError::kNotFound));
#else
  expect("performance states", performance.results().getInvalidRegister(),
         static_cast<int64_t>(desktop::SystemCallError::kNoCall));
#endif

  executor.stop();
}

// Exercises logging, the other channel a program can write to.
//
// It shows that log lines go somewhere different from program output, and that the configured level
// decides which lines are kept. One kept line is enough to test delivery; emitting sample warnings
// and errors on every successful run would only obscure real ones.
//
// It is also the one end-to-end test of a $oneWay method. Nothing is awaited: send() returns
// whether the message was written and there is no reply, which is why this test is straight-line
// code while other service tests are coroutines.
static int useLogging() {
  desktop::base::logInfo("Logging delivery check.");

  // Exercise an alternate tag without emitting another default-level line.
  desktop::base::logTagged(desktop::base::LogLevel::kDebug, "SomethingElse",
                           "Alternate logging tag check.");

  int failures = 0;

  // A program logs under its own name, set from argv[0] before main.
  const auto *tag = desktop::base::logTag();
  debugf("  Lines are tagged \"%s\".\n", tag ? tag : "<none>");
  if (!tag || strcmp(tag, "TestSuite")) {
    debugf("  The tag is not this program's name.\n");
    ++failures;
  }

  // The Logger keeps system.log.level unless the command line requested otherwise: the Loader puts
  // the boot request in every process's environment. Read here rather than assumed, so the suite
  // behaves the same under `--command-line "log=debug"` as under a plain boot, and checks that the
  // request arrived.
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

// The Logger's rule for this program's tag, if it has one.
static desktop::base::Task levelRule(desktop::base::Executor &executor,
                                     desktop::rpc::Logger::Client &logger, const char *tag,
                                     bool &found, ::Level &level, ::Level &fallback,
                                     int &failures) {
  auto answered = co_await logger.levelsRequest().send();
  if (!answered.ok()) {
    debugf("  Asking the Logger for its levels failed with %ld.\n",
           static_cast<long>(answered.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  found = false;
  fallback = answered.results().getDefaultLevel();
  for (auto rule : answered.results().getRules()) {
    if (rule.getTag() == tag) {
      found = true;
      level = rule.getLevel();
    }
  }

  executor.stop();
}

static desktop::base::Task setLevelRule(desktop::base::Executor &executor,
                                        desktop::rpc::Logger::Client &logger, const char *tag,
                                        ::Level level, int &failures) {
  auto request = logger.setLevelRequest();
  request.setTag(tag);
  request.setLevel(level);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    debugf("  Setting %s's level failed with %ld.\n", tag, static_cast<long>(answered.status()));
    ++failures;
  }

  executor.stop();
}

static desktop::base::Task clearLevelRule(desktop::base::Executor &executor,
                                          desktop::rpc::Logger::Client &logger, const char *tag,
                                          desktop::SystemCallError &status) {
  auto request = logger.clearLevelRequest();
  request.setTag(tag);
  auto answered = co_await request.send();
  status = answered.status();
  executor.stop();
}

// Changing a level while programs run. This program checks its own level before every line, so a
// change the Logger makes must reach that check without a restart; see services/output.md.
static int changeLogLevels() {
  const auto *tag = desktop::base::logTag();
  if (!tag) {
    debugf("  This program has no log tag.\n");
    return 1;
  }

  desktop::base::Channel channel;
  if (auto status = openService("logger", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  Opening the Logger failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Logger::kInterfaceId);
  desktop::rpc::Logger::Client logger(transport);
  transport.start();

  int failures = 0;
  auto run = [&](desktop::base::Task task) {
    executor.spawn(std::move(task));
    executor.run();
  };

  // What this run configured, so it can be put back.
  bool configured = false;
  auto original = ::Level::INFO;
  auto fallback = ::Level::INFO;
  run(levelRule(executor, logger, tag, configured, original, fallback, failures));

  run(setLevelRule(executor, logger, tag, ::Level::TRACE, failures));
  if (!desktop::base::logEnabled(desktop::base::LogLevel::kTrace)) {
    debugf("  Trace was still dropped after this program's level was lowered to it.\n");
    ++failures;
  }

  run(setLevelRule(executor, logger, tag, ::Level::ERROR, failures));
  if (desktop::base::logEnabled(desktop::base::LogLevel::kWarning)) {
    debugf("  Warnings were still kept after this program's level was raised to error.\n");
    ++failures;
  }

  bool listed = false;
  auto level = ::Level::INFO;
  run(levelRule(executor, logger, tag, listed, level, fallback, failures));
  if (!listed || (level != ::Level::ERROR)) {
    debugf("  The Logger did not list the level just set.\n");
    ++failures;
  }

  // Put back, whichever way this run had it.
  auto cleared = desktop::SystemCallError::kSuccess;
  if (configured) {
    run(setLevelRule(executor, logger, tag, original, failures));
  } else {
    run(clearLevelRule(executor, logger, tag, cleared));
    if (cleared != desktop::SystemCallError::kSuccess) {
      debugf("  Clearing this program's level failed with %ld.\n", static_cast<long>(cleared));
      ++failures;
    }

    run(clearLevelRule(executor, logger, tag, cleared));
    if (cleared != desktop::SystemCallError::kNotFound) {
      debugf("  Clearing a level that was not set answered %ld.\n", static_cast<long>(cleared));
      ++failures;
    }
  }

  auto restored = static_cast<desktop::base::LogLevel>(configured ? original : fallback);
  for (auto check : {desktop::base::LogLevel::kTrace, desktop::base::LogLevel::kInfo,
                     desktop::base::LogLevel::kError}) {
    if (desktop::base::logEnabled(check) != (check >= restored)) {
      debugf("  After restoring this program's level, %s was %s.\n",
             desktop::base::logLevelName(check),
             desktop::base::logEnabled(check) ? "kept" : "dropped");
      ++failures;
    }
  }

  transport.close();
  return failures;
}

// The monotonic clock in microseconds, which the benchmark uses and trace records are stamped with,
// so differences are meaningful.
static uint64_t nowMicroseconds() {
  timespec now = {};
  if (clock_gettime(CLOCK_MONOTONIC, &now)) {
    return 0;
  }

  return (static_cast<uint64_t>(now.tv_sec) * 1000000) +
         (static_cast<uint64_t>(now.tv_nsec) / 1000);
}

// How long starting a program takes, measured the same way every time.
//
// This is the number changes are judged against, so it must be repeatable and cheap to read: it is
// logged whether or not tracing is on, and `tools/trace-report.py --mode compare` compares two
// runs. The trace says where time within a launch went; this says whether it changed.
//
// The first launch is discarded. It loads the program and libraries cold, through a compressed
// volume and a block device, and including it would make the result depend on what ran before.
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

    auto process = response.handles.process.release();

    // The launch is not finished when the call returns: the first thread has been started but has
    // not run. Waiting for the process to exit makes this measure starting a program, not
    // requesting one.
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

  // run() blocks in portWait until told to stop, so a coroutine that merely finishes would leave
  // the loop waiting for a packet that never comes.
  executor.stop();
}

static int commitFile(const std::string &path);

// Writes a new 32 MB file on the user volume in writes of 4 KB, 64 KB and 1 MB, and logs how long
// each took to write, to close (which writes the file back) and to commit. See
// services/storage.md, Write throughput.
static int measureWrites() {
  constexpr size_t kLength = 32 * 1024 * 1024;
  const std::string path = "/Home/measure-writes";
  int failures = 0;
  for (size_t chunk : {size_t(4096), size_t(65536), size_t(1024 * 1024)}) {
    unlink(path.c_str());
    std::vector<unsigned char> buffer(chunk, 0x5a);
    auto start = nowMicroseconds();
    auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (descriptor < 0) {
      desktop::base::logError("Measuring writes: open said errno %d.", errno);
      return failures + 1;
    }
    size_t done = 0;
    while (done < kLength) {
      if (write(descriptor, buffer.data(), chunk) != static_cast<ssize_t>(chunk)) {
        desktop::base::logError("Measuring writes: write said errno %d.", errno);
        ++failures;
        break;
      }
      done += chunk;
    }
    auto written = nowMicroseconds();
    failures += close(descriptor) != 0;
    auto closed = nowMicroseconds();
    failures += commitFile(path) != 0;
    auto committed = nowMicroseconds();
    auto rate = [&](uint64_t from, uint64_t to) {
      return static_cast<unsigned long long>(to > from ? (done >> 10) * 1000000 / (to - from) : 0);
    };
    desktop::base::logInfo("Measuring writes: %zu MB in %zu-byte writes: writing %llu ms, closing "
                           "%llu ms, committing %llu ms; %llu KB/s writing, %llu KB/s overall.",
                           done >> 20, chunk,
                           static_cast<unsigned long long>((written - start) / 1000),
                           static_cast<unsigned long long>((closed - written) / 1000),
                           static_cast<unsigned long long>((committed - closed) / 1000),
                           rate(start, written), rate(start, committed));
  }
  failures += unlink(path.c_str()) != 0;
  return failures;
}

// Where the boot disk's FAT volume, labeled BOOT, is mounted, or empty when this machine booted
// without one: a network boot, or the second boot of tools/run.py --install.
static std::string bootVolumeMount() {
  auto directory = opendir("/Volumes");
  if (!directory) {
    return {};
  }
  std::string result;
  while (auto entry = readdir(directory)) {
    std::string_view name(entry->d_name);
    if (name == "BOOT" || name.starts_with("BOOT (")) {
      result = "/Volumes/" + std::string(name);
      break;
    }
  }
  closedir(directory);
  return result;
}

// Writes new files to the boot disk's FAT volume and logs how long each took to write, to sync and
// to remove: 4 MB in writes of 4 KB and 64 KB, and 1 MB and 8 MB in one write each, as sysinstall
// writes the kernel and the boot archive. See services/storage.md, FAT.
static int measureFatWrites() {
  auto mount = bootVolumeMount();
  if (mount.empty()) {
    desktop::base::logError("Measuring FAT writes: no BOOT volume is mounted.");
    return 1;
  }

  const std::string path = mount + "/MeasureWrites.bin";
  struct Case {
    size_t length;
    size_t chunk;
  };
  int failures = 0;
  for (auto [length, chunk] : {Case{4 << 20, 4096}, Case{4 << 20, 65536}, Case{1 << 20, 1 << 20},
                               Case{8 << 20, 8 << 20}}) {
    unlink(path.c_str());
    std::vector<unsigned char> buffer(chunk, 0x5a);
    auto start = nowMicroseconds();
    auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (descriptor < 0) {
      desktop::base::logError("Measuring FAT writes: open said errno %d.", errno);
      return failures + 1;
    }
    size_t done = 0;
    while (done < length) {
      if (write(descriptor, buffer.data(), chunk) != static_cast<ssize_t>(chunk)) {
        desktop::base::logError("Measuring FAT writes: write said errno %d.", errno);
        ++failures;
        break;
      }
      done += chunk;
    }
    auto written = nowMicroseconds();
    failures += fsync(descriptor) != 0;
    failures += close(descriptor) != 0;
    auto synced = nowMicroseconds();
    failures += unlink(path.c_str()) != 0;
    auto removed = nowMicroseconds();
    desktop::base::logInfo("Measuring FAT writes: %zu KB in %zu-byte writes: writing %llu ms, "
                           "syncing %llu ms, removing %llu ms; %llu KB/s overall.",
                           done >> 10, chunk,
                           static_cast<unsigned long long>((written - start) / 1000),
                           static_cast<unsigned long long>((synced - written) / 1000),
                           static_cast<unsigned long long>((removed - synced) / 1000),
                           static_cast<unsigned long long>(
                               synced > start ? (done >> 10) * 1000000 / (synced - start) : 0));
  }
  return failures;
}

// The byte at `at` of what writesFatFiles writes. It changes with every 512 bytes as well as with
// every byte, so a cluster stored in the wrong place does not read back the same, which a pattern
// repeating every 256 bytes would on a volume of 512-byte clusters.
static unsigned char fatPatternAt(size_t at) {
  return static_cast<unsigned char>(at * 31 + (at >> 9) * 7 + 1);
}

// Whether `path` is `length` bytes long and holds fatPatternAt's bytes before `zeroFrom` and zeros
// from there.
static bool holdsFatPattern(const std::string &path, size_t length, size_t zeroFrom) {
  std::vector<unsigned char> contents(length + 1);
  auto descriptor = open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    debugf("  opening %s said errno %d.\n", path.c_str(), errno);
    return false;
  }
  size_t got = 0;
  for (ssize_t read = 1; (read > 0) && (got < contents.size()); got += static_cast<size_t>(read)) {
    read = ::read(descriptor, contents.data() + got, contents.size() - got);
    if (read < 0) {
      read = 0;
    }
  }
  close(descriptor);
  if (got != length) {
    debugf("  %s is %zu bytes rather than %zu.\n", path.c_str(), got, length);
    return false;
  }
  for (size_t at = 0; at < length; ++at) {
    if (contents[at] != ((at < zeroFrom) ? fatPatternAt(at) : 0)) {
      debugf("  byte %zu of %s is %u.\n", at, path.c_str(), contents[at]);
      return false;
    }
  }
  return true;
}

static uint64_t freeBytes(const std::string &path);

namespace desktop::removed_test {
int keepsRemovedFiles(const std::string &root);
}

// Removing open files, on the build's data volume and on the boot disk's FAT volume when there is
// one. See removed.cpp.
static int keepsRemovedFiles() {
  auto failures = desktop::removed_test::keepsRemovedFiles(testDataRoot);
  if (auto boot = bootVolumeMount(); !boot.empty()) {
    failures += desktop::removed_test::keepsRemovedFiles(boot);
  }
  return failures;
}

namespace desktop::shared_files_test {
int sharesFiles(const std::string &root);
int sharedFilesChild(const char *request);
} // namespace desktop::shared_files_test

// One file open in several descriptors and in a child process, on the build's data volume, in /tmp
// and on the boot disk's FAT volume when there is one. See sharedfiles.cpp.
static int sharesFiles() {
  debugf("Sharing files between descriptors and processes:\n");
  auto failures = desktop::shared_files_test::sharesFiles(testDataRoot);
  failures += desktop::shared_files_test::sharesFiles("/tmp");
  if (auto boot = bootVolumeMount(); !boot.empty()) {
    failures += desktop::shared_files_test::sharesFiles(boot);
  }
  return failures;
}

// Writing, shrinking and growing a file on the boot disk's FAT volume, the space each takes and
// gives back, and a growth the volume cannot hold, which must change nothing. The writes are of
// 40,000 bytes, a whole number of neither clusters nor pages, so each ends partway through both.
// Skipped on a machine that booted without a BOOT volume. The second boot of tools/run.py
// --install checks what sysinstall wrote from the medium itself, since the firmware boots it.
static int writesFatFiles() {
  debugf("Writing to a FAT volume:\n");
  auto mount = bootVolumeMount();
  if (mount.empty()) {
    debugf("  no BOOT volume is mounted, so nothing is written.\n");
    return 0;
  }

  const std::string path = mount + "/FatWrite.bin";
  constexpr size_t kLength = 1024 * 1024 + 1000;
  constexpr size_t kChunk = 40000;
  constexpr size_t kShorter = 300001;
  constexpr size_t kLonger = 400000;
  int failures = 0;

  // Created before the free space is read, since a name can take a cluster for the directory,
  // which removing it does not give back.
  unlink(path.c_str());
  auto descriptor = open(path.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0644);
  if (descriptor < 0) {
    debugf("  creating %s said errno %d.\n", path.c_str(), errno);
    return 1;
  }
  auto before = freeBytes(mount);

  // More than the volume has free: refused, with nothing taken.
  errno = 0;
  if ((ftruncate(descriptor, static_cast<off_t>(before + 1024 * 1024)) != -1) ||
      (errno != ENOSPC) || (freeBytes(mount) != before)) {
    debugf("  growing past the free space said errno %d, and %llu bytes of %llu are free.\n", errno,
           static_cast<unsigned long long>(freeBytes(mount)),
           static_cast<unsigned long long>(before));
    ++failures;
  }

  std::vector<unsigned char> buffer(kChunk);
  for (size_t done = 0; done < kLength;) {
    auto chunk = std::min(kChunk, kLength - done);
    for (size_t index = 0; index < chunk; ++index) {
      buffer[index] = fatPatternAt(done + index);
    }
    if (write(descriptor, buffer.data(), chunk) != static_cast<ssize_t>(chunk)) {
      debugf("  writing at %zu said errno %d.\n", done, errno);
      ++failures;
      break;
    }
    done += chunk;
  }
  failures += fsync(descriptor) != 0;
  failures += close(descriptor) != 0;

  auto written = freeBytes(mount);
  if (!holdsFatPattern(path, kLength, kLength) || (before - written < kLength)) {
    debugf("  after writing, %llu bytes of %llu are free.\n",
           static_cast<unsigned long long>(written), static_cast<unsigned long long>(before));
    ++failures;
  }

  // Shrinking frees clusters, and growing again must read as zeros past the shorter length: the
  // end of the cluster it ended in, and the clusters added.
  if (truncate(path.c_str(), kShorter) || !holdsFatPattern(path, kShorter, kShorter) ||
      (freeBytes(mount) <= written)) {
    debugf("  shrinking to %zu bytes failed.\n", kShorter);
    ++failures;
  }
  if (truncate(path.c_str(), kLonger) || !holdsFatPattern(path, kLonger, kShorter)) {
    debugf("  growing to %zu bytes failed.\n", kLonger);
    ++failures;
  }

  failures += unlink(path.c_str()) != 0;
  if (freeBytes(mount) != before) {
    debugf("  after removing the file, %llu bytes of %llu are free.\n",
           static_cast<unsigned long long>(freeBytes(mount)),
           static_cast<unsigned long long>(before));
    ++failures;
  }
  return failures;
}

static int benchmarkLaunch() {
  constexpr int kRuns = 10;

  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  the benchmark could not reach the Loader: %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    debugf("  the benchmark has no executor.\n");
    return 1;
  }

  int failures = 0;
  uint64_t durations[kRuns] = {};

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);

  transport.start();
  executor.spawn(launchBenchmark(executor, loader, durations, kRuns, failures));
  executor.run();
  transport.close();

  if (failures) {
    return failures;
  }

  // Sorted for the median. Ten elements, so insertion sort suffices.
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

  // logInfo rather than debugf, since this line must reach the captured console at any log level.
  desktop::base::logInfo(
      "Launch benchmark: %d runs, min %llu us, median %llu us, max %llu us, mean %llu us.", kRuns,
      static_cast<unsigned long long>(durations[0]),
      static_cast<unsigned long long>(durations[kRuns / 2]),
      static_cast<unsigned long long>(durations[kRuns - 1]),
      static_cast<unsigned long long>(total / kRuns));

  // Also recorded in the trace, so a run captured with --trace carries the headline number beside
  // its breakdown.
  desktop::base::traceCounter(desktop::TraceCategory::kApp, "launchMedianMicroseconds",
                              durations[kRuns / 2]);
  desktop::base::traceFlush();

  return 0;
}

// One payload size's results from rpcBenchmark.
struct RpcMeasurement {
  static constexpr int kBatches = 9;
  static constexpr int kTrips = 50;
  static constexpr int kCountedTrips = 200;

  size_t bytes = 0;

  // Nanoseconds per round trip, one figure per batch, sorted once measured.
  uint64_t nanoseconds[kBatches] = {};

  // System calls per hundred round trips on each side.
  uint64_t clientCalls = 0;
  uint64_t serverCalls = 0;
};

// How long an RPC round trip takes, and how many system calls each side makes for one.
//
// Against the test service, a separate process, so each trip crosses address spaces as a real call
// does. The payload is echoed, so it crosses twice; a small one stands for a control call and a
// large one shows what copying costs.
//
// System calls are counted on a separate, untimed run, since reading the clock is itself a call.
// The client's count covers its thread exactly: the benchmark and the reader share it. The
// service's is read through a call of its own before and after, so it also covers half of each of
// those, which together are about one more trip, and the reading's three calls.
static desktop::base::Task rpcBenchmark(desktop::base::Executor &executor,
                                        desktop::rpc::TestService::Client &service,
                                        RpcMeasurement *measurements, size_t count, int &failures) {
  auto echo = [&](const std::vector<uint8_t> &data) -> desktop::rpc::TestService::EchoSend {
    auto request = service.echoRequest();
    request.setData(kj::arrayPtr(data.data(), data.size()));
    return request.send();
  };

  auto serverCalls = [&]() -> desktop::rpc::TestService::SystemCallsSend {
    return service.systemCallsRequest().send();
  };

  for (size_t index = 0; index < count; ++index) {
    auto &measurement = measurements[index];
    std::vector<uint8_t> data(measurement.bytes, 0x5a);

    // Warms the caches, the allocators and both executors' buffers.
    for (int trip = 0; trip < 10; ++trip) {
      auto response = co_await echo(data);
      if (!response.ok() || (response.results().getData().size() != data.size())) {
        debugf("  the %zu-byte echo failed: %ld.\n", data.size(),
               static_cast<long>(response.status()));
        ++failures;
        executor.stop();
        co_return;
      }
    }

    auto serverBefore = co_await serverCalls();
    auto clientBefore = desktop::base::threadSystemCalls();
    for (int trip = 0; trip < RpcMeasurement::kCountedTrips; ++trip) {
      co_await echo(data);
    }
    auto clientAfter = desktop::base::threadSystemCalls();
    auto serverAfter = co_await serverCalls();

    if (!serverBefore.ok() || !serverAfter.ok() || !clientBefore || !clientAfter) {
      debugf("  the system call counts could not be read.\n");
      ++failures;
      executor.stop();
      co_return;
    }

    // Less the three calls each reading makes, which the later reading counts and the earlier does
    // not.
    measurement.clientCalls =
        (clientAfter - clientBefore - 3) * 100 / RpcMeasurement::kCountedTrips;
    measurement.serverCalls =
        (serverAfter.results().getCount() - serverBefore.results().getCount() - 3) * 100 /
        (RpcMeasurement::kCountedTrips + 1);

    for (int batch = 0; batch < RpcMeasurement::kBatches; ++batch) {
      auto started = nowMicroseconds();
      for (int trip = 0; trip < RpcMeasurement::kTrips; ++trip) {
        co_await echo(data);
      }
      measurement.nanoseconds[batch] =
          (nowMicroseconds() - started) * 1000 / RpcMeasurement::kTrips;
    }

    std::sort(std::begin(measurement.nanoseconds), std::end(measurement.nanoseconds));
  }

  executor.stop();
}

// Both kinds of client: one whose reader runs on an executor, and a blocking one, whose calls are
// channelCall on this thread. The same coroutine drives both, since a blocking call's awaiter is
// complete when it is made.
static int benchmarkRpc() {
  struct Mode {
    const char *name;
    bool blocking;
    const char *smallCounter;
    const char *clientCounter;
  };
  const Mode modes[] = {
      {"executor", false, "rpcSmallNanoseconds", "rpcClientCallsPer100Trips"},
      {"blocking", true, "rpcBlockingSmallNanoseconds", "rpcBlockingClientCallsPer100Trips"},
  };

  for (const auto &mode : modes) {
    desktop::base::Channel channel;
    if (auto status = openService("testservice", channel);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  the benchmark could not reach the test service: %ld.\n", static_cast<long>(status));
      return 1;
    }

    desktop::base::Executor executor;
    if (!executor.valid()) {
      debugf("  the benchmark has no executor.\n");
      return 1;
    }

    RpcMeasurement measurements[2];
    measurements[0].bytes = 64;
    measurements[1].bytes = 16384;
    int failures = 0;

    auto transport =
        mode.blocking
            ? std::make_unique<desktop::base::rpc::Client>(std::move(channel),
                                                           desktop::rpc::TestService::kInterfaceId)
            : std::make_unique<desktop::base::rpc::Client>(executor, std::move(channel),
                                                           desktop::rpc::TestService::kInterfaceId);
    desktop::rpc::TestService::Client service(*transport);

    transport->start();
    executor.spawn(rpcBenchmark(executor, service, measurements, 2, failures));
    executor.run();
    transport->close();
    executor.drain();

    if (failures) {
      return failures;
    }

    for (auto &measurement : measurements) {
      constexpr int kMiddle = RpcMeasurement::kBatches / 2;

      // logInfo, as for the launch benchmark, so this reaches the captured console at any level.
      desktop::base::logInfo(
          "RPC benchmark: %s client, %zu-byte echo, %d batches of %d, median %llu ns per round "
          "trip (min %llu, max %llu); %llu.%02llu client and %llu.%02llu service system calls per "
          "round trip.",
          mode.name, measurement.bytes, RpcMeasurement::kBatches, RpcMeasurement::kTrips,
          static_cast<unsigned long long>(measurement.nanoseconds[kMiddle]),
          static_cast<unsigned long long>(measurement.nanoseconds[0]),
          static_cast<unsigned long long>(measurement.nanoseconds[RpcMeasurement::kBatches - 1]),
          static_cast<unsigned long long>(measurement.clientCalls / 100),
          static_cast<unsigned long long>(measurement.clientCalls % 100),
          static_cast<unsigned long long>(measurement.serverCalls / 100),
          static_cast<unsigned long long>(measurement.serverCalls % 100));
    }

    desktop::base::traceCounter(desktop::TraceCategory::kApp, mode.smallCounter,
                                measurements[0].nanoseconds[RpcMeasurement::kBatches / 2]);
    desktop::base::traceCounter(desktop::TraceCategory::kApp, mode.clientCounter,
                                measurements[0].clientCalls);
    if (!mode.blocking) {
      desktop::base::traceCounter(desktop::TraceCategory::kApp, "rpcLargeNanoseconds",
                                  measurements[1].nanoseconds[RpcMeasurement::kBatches / 2]);
      desktop::base::traceCounter(desktop::TraceCategory::kApp, "rpcServiceCallsPer100Trips",
                                  measurements[0].serverCalls);
    }
  }
  desktop::base::traceFlush();

  return 0;
}

// One blocking client used by several threads at once: each call's reply reaches the thread that
// made it, whatever the order the service answers in. See base::rpc::Client.
static int useBlockingRpc() {
  desktop::base::Channel channel;
  if (auto status = openService("testservice", channel);
      status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Blocking RPC: the test service could not be reached: %ld.",
                            static_cast<long>(status));
    return 1;
  }

  desktop::base::rpc::Client transport(std::move(channel), desktop::rpc::TestService::kInterfaceId);
  desktop::rpc::TestService::Client service(transport);
  if (!transport.blocking()) {
    desktop::base::logError("Blocking RPC: a client made without an executor is not blocking.");
    return 1;
  }

  constexpr int kThreads = 4;
  constexpr int kCalls = 100;
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int thread = 0; thread < kThreads; ++thread) {
    threads.emplace_back([&, thread] {
      for (int call = 0; call < kCalls; ++call) {
        // Sizes and contents differ by thread and call, so a reply given to the wrong thread is
        // seen.
        std::vector<uint8_t> data(static_cast<size_t>(16 + thread * 512 + call),
                                  static_cast<uint8_t>(thread * kCalls + call));
        auto request = service.echoRequest();
        request.setData(kj::arrayPtr(data.data(), data.size()));
        auto response = request.send().wait();
        if (!response.ok()) {
          desktop::base::logError("Blocking RPC: thread %d's call %d failed with %ld.", thread,
                                  call, static_cast<long>(response.status()));
          failures.fetch_add(1);
          return;
        }

        auto echoed = response.results().getData();
        if ((echoed.size() != data.size()) || memcmp(echoed.begin(), data.data(), data.size())) {
          desktop::base::logError("Blocking RPC: thread %d's call %d was answered with %zu bytes "
                                  "for another call.",
                                  thread, call, echoed.size());
          failures.fetch_add(1);
          return;
        }
      }
    });
  }
  for (auto &thread : threads) {
    thread.join();
  }

  return failures.load();
}

// Exercises tracing: the category filter, the record buffer, and the format a flush writes to the
// debug port.
//
// This cannot check that the bytes decode, since the reader is tools/trace-report.py on the build
// machine, and nothing in the guest can distinguish a wrongly written record from a wrongly read
// one. So this emits a pattern the host test constructs independently (a span with two nested
// children and a known gap between them), and tools/trace_report_test.py compares them.
static int useTracing() {
  int failures = 0;

  // The category names DESKTOP_TRACE uses, parsed only here.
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

  // An unrecognized name is ignored rather than rejected, so a category added later does not stop
  // an older program from starting.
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

  // The pattern: nested spans, a counter, an instant and both ends of a flow, so every record kind
  // the host decodes appears in a real trace.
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

  // Off again, so the rest of the suite is not traced and the console carries only this case's
  // block.
  desktop::base::traceSetCategories(before);

  if (desktop::base::traceEnabled(desktop::TraceCategory::kApp) && !before) {
    debugf("  Tracing stayed on after it was turned off.\n");
    ++failures;
  }

  // A disabled category costs a branch and records nothing. The absence cannot be observed
  // directly, so this checks that the calls are safe.
  desktop::base::traceInstant(desktop::TraceCategory::kBlock, "testTraceDisabled");
  desktop::base::traceFlush();

  return failures;
}

// Exercises the kernel's tracing: the mask, the buffers allocated on first use, and the flush that
// drains them.
//
// It cannot check content, for the same reason as the case above. A run with
// -Dtrace_categories=sched instead checks that the report's per-process processor time agrees with
// the statistics service over the same interval: two independent measurements of one number.
static int useKernelTracing() {
  int failures = 0;

  uint64_t previous = ~uint64_t{0};
  if (desktop::base::traceControl(desktop::traceCategoryBit(desktop::TraceCategory::kSched),
                                  &previous) != desktop::SystemCallError::kSuccess) {
    debugf("  The kernel would not take a trace mask.\n");
    ++failures;
  }

  // Returning the previous mask lets a caller scope tracing to what it measures and restore what it
  // found.
  if (previous == ~uint64_t{0}) {
    debugf("  traceControl did not answer with the previous mask.\n");
    ++failures;
  }

  // Something for the scheduler to record: a sleep gives up the processor, which is the switch
  // recorded.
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

// Exercises a service nothing had started: declared in a manifest, found by name, and started on
// request.
//
// Twice; the second is the point. A service is one process however many callers it has, so the
// second open must join the running instance rather than start another, as the Loader's log shows.
// That distinguishes a service registry from a launcher.
// The Loader gives a service the priority its manifest declares, before its first thread runs.
// TestService declares above-normal, so it and every thread it has run at level 5: the manifest
// key, the Loader's use of its own System handle, and the kernel's levels, end to end.
static int useServicePriority() {
  // Opening the service starts it if it is not running.
  desktop::base::Channel channel;
  if (auto status = openService("testservice", channel);
      status != desktop::SystemCallError::kSuccess) {
    debugf("  the test service could not be reached: %ld.\n", static_cast<long>(status));
    return 1;
  }

  constexpr std::string_view kName = "TestService";
  constexpr auto kLevel = static_cast<uint8_t>(desktop::ProcessPriority::kAboveNormal);

  desktop::ProcessListEntry found = {};
  uint64_t after = 0;
  for (;;) {
    desktop::ProcessListEntry entries[8];
    size_t reported = std::size(entries);
    if (desktop::base::processList(after, entries, &reported) !=
        desktop::SystemCallError::kSuccess) {
      debugf("  processList failed.\n");
      return 1;
    }

    for (size_t i = 0; i < reported; ++i) {
      if (std::string_view(entries[i].name, entries[i].nameLength) == kName) {
        found = entries[i];
      }
    }

    if (found.id || (reported < std::size(entries))) {
      break;
    }

    after = entries[reported - 1].id + 1;
  }

  if (!found.id) {
    debugf("  the test service was not listed.\n");
    return 1;
  }

  int failures = 0;
  if (found.priority != kLevel) {
    debugf("  the test service runs at %u, expected %u.\n", static_cast<unsigned>(found.priority),
           static_cast<unsigned>(kLevel));
    ++failures;
  }

  desktop::ThreadListEntry threads[16];
  size_t reported = std::size(threads);
  if (desktop::base::threadList(found.id, 0, threads, &reported) !=
          desktop::SystemCallError::kSuccess ||
      !reported) {
    debugf("  the test service's threads could not be listed.\n");
    return failures + 1;
  }

  for (size_t i = 0; i < reported; ++i) {
    if (threads[i].absolutePriority != kLevel) {
      debugf("  test service thread %llu runs at %u, expected %u.\n",
             static_cast<unsigned long long>(threads[i].id),
             static_cast<unsigned>(threads[i].absolutePriority), static_cast<unsigned>(kLevel));
      ++failures;
    }
  }

  return failures;
}

static int useServices() {
  debugf("Opening a service nothing had started:\n");

  int failures = 0;
  for (int turn = 1; turn <= 2; ++turn) {
    desktop::base::Channel channel;
    if (auto status = openService("testservice", channel);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  turn %d: opening \"testservice\" failed with %ld.\n", turn,
             static_cast<long>(status));
      return failures + 1;
    }

    debugf("  turn %d: opened \"testservice\" and got channel %llu.\n", turn,
           static_cast<unsigned long long>(static_cast<uint64_t>(channel.handle())));

    desktop::base::Executor executor;
    if (!executor.valid()) {
      return failures + 1;
    }

    desktop::base::rpc::Client transport(executor, std::move(channel),
                                         desktop::rpc::TestService::kInterfaceId);
    desktop::rpc::TestService::Client testService(transport);

    transport.start();
    executor.spawn(testServiceCaller(executor, testService, turn, failures));
    executor.run();

    transport.close();
  }

  // A name no manifest declares. The registry must answer that it does not know the name, rather
  // than stopping or starting something that fails later.
  desktop::base::Channel nothing;
  auto status = openService("nothing", nothing);
  debugf("  opening a name nothing declares answered %ld.\n", static_cast<long>(status));

  if (status == desktop::SystemCallError::kSuccess) {
    debugf("  it should not have succeeded.\n");
    ++failures;
  }

  return failures;
}

// Two opens in flight in one process at once, on different executors, as when a coroutine waits on
// an open while a library opens the Logger synchronously on its own executor. Each opener has a
// registry channel of its own, so each must be answered with what it asked for. See
// services/loader/service_registry.capnp.
//
// The first open is the Loader, which the Loader answers itself, and the second needs the Virtual
// File System's connect, so on one shared channel the second opener would read the first's reply.
static int useRegistryChannels() {
  debugf("Opening services on registry channels of their own:\n");

  int failures = 0;

  // The bootstrap channel connects and nothing else, so it must refuse an open.
  {
    desktop::base::Executor executor;
    if (!executor.valid()) {
      return 1;
    }

    // Lent to the client and taken back below: the process keeps using its bootstrap channel.
    desktop::base::rpc::Client transport(executor,
                                         desktop::base::Channel(desktop::base::bootstrapChannel()),
                                         desktop::rpc::ServiceRegistry::kInterfaceId);
    desktop::rpc::ServiceRegistry::Client registry(transport);
    transport.start();

    auto status = desktop::SystemCallError::kSuccess;
    executor.spawn([](desktop::base::Executor &executor,
                      desktop::rpc::ServiceRegistry::Client &registry,
                      desktop::SystemCallError &status) -> desktop::base::Task {
      auto request = registry.openRequest();
      request.setName("loader");
      auto opened = co_await request.send();
      status = opened.status();
      if (opened.ok()) {
        desktop::base::handleClose(opened.handles.service.release());
      }
      executor.stop();
    }(executor, registry, status));
    executor.run();
    (void)transport.take().release();
    executor.drain();

    debugf("  opening on the bootstrap channel answered %ld.\n", static_cast<long>(status));
    if (status != desktop::SystemCallError::kAccessDenied) {
      desktop::base::logError("The bootstrap channel answered an open with %ld, not kAccessDenied.",
                              static_cast<long>(status));
      ++failures;
    }
  }

  desktop::base::Executor first;
  desktop::base::Executor second;
  if (!first.valid() || !second.valid()) {
    return failures + 1;
  }

  auto open = [](desktop::base::Executor &executor, const char *name, desktop::ChannelHandle &found,
                 desktop::SystemCallError &status) -> desktop::base::Task {
    auto opened = co_await desktop::base::openService(executor, name);
    status = opened.status();
    if (opened.ok()) {
      found = opened.handles.service.release();
    }
    executor.stop();
  };

  // Runs until the open waits for its reply, which leaves it in flight. The Loader answers this
  // itself and may have already, in which case the open finished inside drain(), which ignores
  // its stop(), so running the executor again would wait for nothing.
  desktop::ChannelHandle loaderHandle;
  auto loaderStatus = desktop::SystemCallError::kCanceled;
  first.spawn(open(first, "loader", loaderHandle, loaderStatus));
  first.drain();

  desktop::ChannelHandle namespaceHandle;
  auto namespaceStatus = desktop::SystemCallError::kCanceled;
  second.spawn(open(second, "vfs", namespaceHandle, namespaceStatus));
  second.run();

  if (loaderStatus == desktop::SystemCallError::kCanceled) {
    first.run();
  }

  debugf("  the Loader opened with %ld and the namespace with %ld.\n",
         static_cast<long>(loaderStatus), static_cast<long>(namespaceStatus));
  if (!loaderHandle.isValid() || !namespaceHandle.isValid()) {
    desktop::base::logError("An open with another in flight failed.");
    return failures + 1;
  }

  desktop::base::Channel loaderChannel{desktop::base::ChannelRef(loaderHandle)};
  desktop::base::Channel namespaceChannel{desktop::base::ChannelRef(namespaceHandle)};

  // Each channel answers its own interface. A channel to anything else would drop the call.
  auto namespaceAnswered = desktop::SystemCallError::kCanceled;
  {
    desktop::base::rpc::Client transport(second, std::move(namespaceChannel),
                                         desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client vfs(transport);
    transport.start();
    second.spawn([](desktop::base::Executor &executor, desktop::rpc::Vfs::Client &vfs,
                    desktop::SystemCallError &status) -> desktop::base::Task {
      auto got = co_await vfs.rootRequest().send();
      status = got.status();
      if (got.ok()) {
        desktop::base::handleClose(got.handles.root.release());
      }
      executor.stop();
    }(second, vfs, namespaceAnswered));
    second.run();
    transport.stop();
    second.drain();
  }

  auto loaderAnswered = desktop::SystemCallError::kCanceled;
  {
    desktop::base::rpc::Client transport(first, std::move(loaderChannel),
                                         desktop::rpc::Loader::kInterfaceId);
    desktop::rpc::Loader::Client loader(transport);
    transport.start();
    first.spawn([](desktop::base::Executor &executor, desktop::rpc::Loader::Client &loader,
                   desktop::SystemCallError &status) -> desktop::base::Task {
      // Nothing was opened at base zero, so the Loader refuses it.
      auto request = loader.closeObjectRequest();
      request.setBase(0);
      status = (co_await request.send()).status();
      executor.stop();
    }(first, loader, loaderAnswered));
    first.run();
    transport.stop();
    first.drain();
  }

  debugf("  the namespace answered root with %ld and the Loader closeObject with %ld.\n",
         static_cast<long>(namespaceAnswered), static_cast<long>(loaderAnswered));
  if (namespaceAnswered != desktop::SystemCallError::kSuccess ||
      loaderAnswered != desktop::SystemCallError::kNotFound) {
    desktop::base::logError("A service opened with another in flight was not the one asked for.");
    ++failures;
  }

  return failures;
}

// Asks the Device Manager what it bound.
//
// Opening "devices" starts the manager, which reads the device table, matches it against driver
// manifests and gives each device to its driver, so by the time this is answered the machine is
// enumerated and bound. That is deliberate: the manager finishes binding before answering its first
// caller, so the first list() sees the finished result.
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

  // Every machine this runs on has something a driver takes. The count depends on the board, so it
  // is not checked.
  if (!names.size()) {
    debugf("  nothing bound, and both machines have something that should.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  // A bound device can be reached by its name, end to end: the manager tells the driver about the
  // caller, the driver accepts the channel, and the result is a connection to the device.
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
         static_cast<unsigned long long>(static_cast<uint64_t>(opened.handles.device.handle())));
  desktop::base::handleClose(opened.handles.device.release());

  // The entropy class. A machine without such a device is not a failure (the PC's hardware set has
  // none), so this asks and continues if nothing is found.
  //
  // Everything below awaits in this coroutine rather than spawning tasks and running the executor
  // again. A nested run() works until the first suspension after it: stop() clears the flag the
  // outer loop runs on, so that loop exits and everything after is silently skipped.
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
      desktop::base::rpc::Client entropyTransport(executor, entropyDevice.handles.device.take(),
                                                  desktop::rpc::Entropy::kInterfaceId);
      desktop::rpc::Entropy::Client entropy(entropyTransport);
      entropyTransport.start();

      // Twice, with both printed. This covers the whole driver: it mapped the device's registers
      // uncached, negotiated features, queued a buffer the device reads by physical address, waited
      // on a real interrupt, and returned what the device wrote. Two identical reads would mean it
      // was reading its own zeroed buffer.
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

      entropyTransport.close();
    }
  }

  // One keyboard, whichever the device set provides: virtio on the machine's transport, USB on
  // xHCI, or the PC's PS/2 controller. Opening it is enough; a read correctly waits for a person,
  // which an automated test must not do.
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
      desktop::base::handleClose(keyboard.handles.device.release());
    }
  }

  // The block class: every disk the bus enumerated can be opened and queried. Contents are not read
  // here; the file system tests below read the volumes mounted from them, which is where a driver
  // reading the wrong block shows up.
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

      desktop::base::rpc::Client blockTransport(executor, blockDevice.handles.device.take(),
                                                desktop::rpc::Block::kInterfaceId);
      desktop::rpc::Block::Client disk(blockTransport);
      blockTransport.start();

      auto described = co_await disk.infoRequest().send();
      if (!described.ok()) {
        debugf("  asking %s about itself failed with %ld.\n", name.cStr(),
               static_cast<long>(described.status()));
        ++failures;
        blockTransport.close();
        continue;
      }

      auto blocks = described.results().getBlockCount();
      auto discards = described.results().getDiscards();
      printf("  %s: %llu blocks of %u bytes%s%s.\n", name.cStr(),
             static_cast<unsigned long long>(blocks), described.results().getBlockSize(),
             described.results().getReadOnly() ? ", read only" : "", discards ? ", discards" : "");

      // Only requests the device must refuse, since these disks hold the volumes the system runs
      // from. A device that discards checks the range first; one that does not refuses whatever is
      // asked. The volume tests show discards reaching a disk.
      auto discardOf = [&disk](uint64_t at, uint64_t count) {
        auto request = disk.discardRequest();
        request.setBlock(at);
        request.setCount(count);
        return request.send();
      };
      auto none = co_await discardOf(0, 0);
      auto past = co_await discardOf(blocks, 1);
      auto across = co_await discardOf(blocks - 1, 2);
      auto expected = [discards](desktop::SystemCallError status, desktop::SystemCallError wanted) {
        return status == (discards ? wanted : desktop::SystemCallError::kNoCall);
      };
      if (!expected(none.status(), desktop::SystemCallError::kInvalid) ||
          !expected(past.status(), desktop::SystemCallError::kOutOfBounds) ||
          !expected(across.status(), desktop::SystemCallError::kOutOfBounds)) {
        debugf("  %s answered discards of nothing, past its end and across it with %ld, %ld and "
               "%ld.\n",
               name.cStr(), static_cast<long>(none.status()), static_cast<long>(past.status()),
               static_cast<long>(across.status()));
        ++failures;
      }

      blockTransport.close();
    }
  }

  // A name no device has is rejected rather than answered with something.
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

// A buffer a Block connection lent, mapped here. Transfers name it by `id`, on that connection
// only. See drivers/block.capnp.
struct LentBuffer {
  uint32_t id = 0;
  desktop::base::Pageset pages;
  desktop::base::Vmar vmar;
  unsigned char *bytes = nullptr;
};

// Borrows `size` bytes from `block` into `into`. False if it would not lend them.
static desktop::base::Async<bool> borrowBuffer(desktop::rpc::Block::Client &block, uint64_t size,
                                               LentBuffer &into) {
  auto request = block.allocateRequest();
  request.setSize(size);
  auto lent = co_await request.send();
  if (!lent.ok()) {
    debugf("  borrowing %llu bytes failed with %ld.\n", static_cast<unsigned long long>(size),
           static_cast<long>(lent.status()));
    co_return false;
  }

  into.id = lent.results().getBuffer();
  into.pages = lent.handles.pages.take();
  if (into.pages.size() != ((size + 0xfff) & ~uint64_t{0xfff})) {
    debugf("  borrowing %llu bytes lent %zu.\n", static_cast<unsigned long long>(size),
           into.pages.size());
    co_return false;
  }
  into.vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, size);
  into.bytes = reinterpret_cast<unsigned char *>(
      into.vmar.map(into.pages, size, desktop::MemoryPermissions::kReadWrite,
                    desktop::MemoryCache::kWriteBack, 0, into.vmar.start()));
  co_return true;
}

// Reads `count` blocks at `at` into the start of a borrowed buffer, all of them or false.
static desktop::base::Async<bool> readBlocks(desktop::rpc::Block::Client &block, uint64_t at,
                                             uint32_t count, const LentBuffer &into) {
  auto request = block.readRequest();
  request.setBlock(at);
  request.setCount(count);
  request.setBuffer(into.id);
  request.setOffset(0);
  auto answer = co_await request.send();
  co_return answer.ok() && (answer.results().getTransferred() == count);
}

// Asks every device to prepare for the machine stopping, then reads the first block of every disk
// straight from its driver, past any cache. A prepared device must go on serving, since services
// page code in until the power goes and the stop may fail: on the hardware device set this wakes
// the SATA disks from standby and brings the NVMe controller back from its shutdown. See
// services/power.md.
static desktop::base::Task preparedDevicesCaller(desktop::base::Executor &executor,
                                                 desktop::rpc::DeviceRegistry::Client &devices,
                                                 int &failures) {
  auto prepared = co_await devices.prepareToStopRequest().send();
  if (!prepared.ok()) {
    debugf("  preparing the devices failed with %ld.\n", static_cast<long>(prepared.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  debugf("  prepared %u device(s).\n", prepared.results().getPrepared());

  auto listRequest = devices.listRequest();
  listRequest.setClass("block");
  auto listed = co_await listRequest.send();
  if (!listed.ok() || !listed.results().getDevices().size()) {
    debugf("  listing the disks failed with %ld.\n", static_cast<long>(listed.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  for (auto name : listed.results().getDevices()) {
    auto openRequest = devices.openRequest();
    openRequest.setName(name);
    auto opened = co_await openRequest.send();
    if (!opened.ok()) {
      debugf("  opening %s failed with %ld.\n", name.cStr(), static_cast<long>(opened.status()));
      ++failures;
      continue;
    }

    desktop::base::rpc::Client blockTransport(executor, opened.handles.device.take(),
                                              desktop::rpc::Block::kInterfaceId);
    desktop::rpc::Block::Client disk(blockTransport);
    blockTransport.start();

    auto described = co_await disk.infoRequest().send();
    LentBuffer buffer;
    if (!described.ok() || (described.results().getBlockSize() > 0x1000) ||
        !co_await borrowBuffer(disk, 0x1000, buffer) || !co_await readBlocks(disk, 0, 1, buffer)) {
      debugf("  reading %s after preparing it failed.\n", name.cStr());
      ++failures;
    }

    blockTransport.close();
  }

  executor.stop();
  co_return;
}

static int usePreparedDevices() {
  debugf("Reading every disk after preparing the devices for a stop:\n");

  desktop::base::Channel channel;
  if (auto status = openService("devices", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"devices\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client devices(transport);

  transport.start();
  executor.spawn(preparedDevicesCaller(executor, devices, failures));
  executor.run();

  transport.close();
  return failures;
}

static int useDevices() {
  debugf("Asking what the device manager bound:\n");

  desktop::base::Channel channel;
  if (auto status = openService("devices", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"devices\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client devices(transport);

  transport.start();
  executor.spawn(deviceRegistryCaller(executor, devices, failures));
  executor.run();

  transport.close();
  return failures;
}

// Opens one device by name from the registry, as a step a device class's caller takes before using
// its interface.
static desktop::base::Task openDevice(desktop::base::Executor &executor,
                                      desktop::rpc::DeviceRegistry::Client &devices,
                                      const char *name, desktop::base::Channel &channel,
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

  channel = opened.handles.device.take();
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
  layout = {3, 2, 16, 4, 0xff0000, 0xff00, 0xff, 0xff000000};
  memset(output, 0xa5, sizeof(output));
  desktop::firmwarefb::clear(layout, output + 4);
  for (size_t i = 0; i < sizeof(output); ++i) {
    auto row = (i - 4) % 16;
    auto visible = i >= 4 && i < 36 && row < 12;
    expect(output[i] == (visible ? 0 : 0xa5), "blanking missed a pixel or touched padding");
  }
  return failures;
}

// Presents GPU memory on the AMD GPU's display, at the display's mode, which the check needs and
// libgpu does not report. See apps/testsuite/amdgpu.cpp.
static int presentOnAmdGpu() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  int failures = 0;
  desktop::base::Channel devices;
  if (auto status = openService("devices", devices); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"devices\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }
  desktop::base::Channel device;
  {
    desktop::base::rpc::Client transport(executor, std::move(devices),
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(openDevice(executor, registry, "display/0", device, failures));
    executor.run();
    transport.stop();
  }
  if (!device.valid()) {
    return failures ? failures : 1;
  }

  uint32_t width = 0;
  uint32_t height = 0;
  {
    desktop::base::rpc::Client transport(executor, std::move(device),
                                         desktop::rpc::Display::kInterfaceId);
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
    }(executor, display, width, height));
    executor.run();
    transport.stop();
  }
  if (!width || !height) {
    debugf("  display/0 reported no mode.\n");
    return 1;
  }
  return desktop::testAmdGpuPresentation(width, height);
}

// Exercise the selected display through the same shared-memory contract as the compositor.
// `firmware` is a display in the mode firmware set, which must match the firmware's handoff.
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

  desktop::base::Pageset pixels(frame.handles.pages.release());
  auto extent = pixels.size();
  if (extent < static_cast<size_t>(stride) * height) {
    debugf("  the framebuffer is %llu bytes, which is less than the mode needs.\n",
           static_cast<unsigned long long>(extent));
    ++failures;
    executor.stop();
    co_return;
  }

  auto reservation = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  auto *base = reinterpret_cast<uint8_t *>(
      reservation.map(pixels, extent, desktop::MemoryPermissions::kReadWrite,
                      desktop::MemoryCache::kWriteBack, 0, reservation.start()));

  // Four quadrants of flat color, a picture that is obviously right or wrong from across a room,
  // and that a wrong stride cannot produce by accident.
  constexpr uint32_t kColors[] = {0x00c04040, 0x0040c040, 0x004040c0, 0x00c0c040};
  for (uint32_t y = 0; y < height; ++y) {
    auto *row = reinterpret_cast<uint32_t *>(base + static_cast<size_t>(y) * stride);
    for (uint32_t x = 0; x < width; ++x) {
      row[x] = kColors[((y >= height / 2) ? 2 : 0) + ((x >= width / 2) ? 1 : 0)];
    }
  }

  // Flushes `rectangles`, each {x, y, width, height}, in one call.
  auto flush = [&](std::initializer_list<std::array<uint32_t, 4>> rectangles) {
    auto request = display.flushRequest();
    auto list = request.initRectangles(static_cast<unsigned>(rectangles.size()));
    unsigned index = 0;
    for (const auto &rectangle : rectangles) {
      list[index].setX(rectangle[0]);
      list[index].setY(rectangle[1]);
      list[index].setWidth(rectangle[2]);
      list[index].setHeight(rectangle[3]);
      ++index;
    }
    return request.send();
  };

  auto shown = co_await flush({{0, 0, width, height}});

  if (!shown.ok()) {
    debugf("  flushing the whole screen failed with %ld.\n", static_cast<long>(shown.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  debugf("  painted %ux%u and put it on the screen.\n", width, height);

  // What the screen shows is answered at once for a caller that has seen nothing. Which connection
  // flushed last is not checked: the compositor answers a flush of its screen with its own.
  auto showing = co_await [&] {
    auto request = display.showingRequest();
    request.setSince(0);
    return request.send();
  }();
  if (!showing.ok()) {
    debugf("  asking what the screen shows failed with %ld.\n",
           static_cast<long>(showing.status()));
    ++failures;
  } else if (!showing.results().getGeneration() ||
             (showing.results().getFlushedHere() && !showing.results().getFramebuffer())) {
    debugf("  the screen shows generation %u, framebuffer %d, flushed here %d.\n",
           showing.results().getGeneration(), showing.results().getFramebuffer(),
           showing.results().getFlushedHere());
    ++failures;
  }

  // A rectangle past the edge is clipped rather than rejected, so a caller that rounded outward
  // need not be exact, and one wholly outside the mode is skipped without failing the others.
  auto clipped = co_await flush({{0, 0, 16, 16},
                                 {width - 8, height - 8, 4096, 4096},
                                 {width, height, 16, 16},
                                 {width / 2, height / 2, 16, 16}});

  if (!clipped.ok()) {
    debugf("  rectangles past the edge were refused with %ld, and should have been clipped.\n",
           static_cast<long>(clipped.status()));
    ++failures;
  }

  auto empty = co_await flush({});
  if (!empty.ok()) {
    debugf("  flushing no rectangles failed with %ld.\n", static_cast<long>(empty.status()));
    ++failures;
  }

  // Blanking, a flush while blank, and unblanking, each asked twice since asking for the current
  // state does nothing. What reaches the screen is not read back; this checks the calls are
  // answered, and leaves the display lit for the compositor.
  for (auto blanked : {true, true, false, false}) {
    auto request = display.blankRequest();
    request.setBlanked(blanked);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      debugf("  %s the display failed with %ld.\n", blanked ? "blanking" : "unblanking",
             static_cast<long>(answered.status()));
      ++failures;
    }

    if (blanked) {
      auto hidden = co_await flush({{0, 0, width, height}});
      if (!hidden.ok()) {
        debugf("  flushing a blank display failed with %ld.\n", static_cast<long>(hidden.status()));
        ++failures;
      }
    }
  }

  // The brightness, which only a display with a backlight it controls has. One that has it keeps a
  // level it is given, and is put back to where it was. How bright the panel is is not read back.
  auto brightness = co_await display.brightnessRequest().send();
  if (brightness.ok()) {
    auto was = brightness.results().getLevel();
    debugf("  the display's brightness is %u/65535.\n", was);
    for (uint16_t level : {static_cast<uint16_t>(was ^ 0x8000), was}) {
      auto request = display.setBrightnessRequest();
      request.setLevel(level);
      auto set = co_await request.send();
      auto read = co_await display.brightnessRequest().send();
      if (!set.ok() || !read.ok() || (read.results().getLevel() != level)) {
        debugf("  setting the brightness to %u said %ld, and reading it back said %ld with %u.\n",
               level, static_cast<long>(set.status()), static_cast<long>(read.status()),
               read.ok() ? read.results().getLevel() : 0);
        ++failures;
      }
    }
  } else if (brightness.status() != desktop::SystemCallError::kNoCall) {
    debugf("  asking for the brightness failed with %ld, where a display without a backlight "
           "answers kNoCall.\n",
           static_cast<long>(brightness.status()));
    ++failures;
  }

  // Watching for a mode other than the known one. A caller that is behind is answered immediately,
  // so a terminal does not hang on a change it already learned about another way.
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

  // One that is current stays pending. Nothing resizes a window here, so the check is that it is
  // still waiting after another round trip, and that leaving it pending costs the display nothing,
  // since the transport is closed on leaving useDisplay and the driver keeps the context until
  // then.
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

// The window system, from the protocol up. See services/windows.md.
//
// Opening "windows" starts the compositor, which takes the display and lays out existing windows,
// so the first configure gets a complete answer.
static desktop::base::Task windowCaller(desktop::base::Executor &executor,
                                        desktop::rpc::Compositor::Client &compositor,
                                        uint32_t displayWidth, uint32_t displayHeight,
                                        int &failures) {
  // A window needs a process to charge its buffers to.
  auto unpaid = co_await [&] {
    auto request = compositor.createWindowRequest();
    request.setTitle("Test");
    return request.send();
  }();
  if (unpaid.status() != desktop::SystemCallError::kAccessDenied) {
    debugf("  a window with no process to charge was not refused (%ld).\n",
           static_cast<long>(unpaid.status()));
    ++failures;
  }

  auto made = co_await [&] {
    auto request = compositor.createWindowRequest();
    request.setTitle("Test");
    request.handles.payer =
        desktop::base::ProcessRef(desktop::kCurrentProcess)
            .duplicate(desktop::ProcessRights::kCharge | desktop::ProcessRights::kTransfer);
    return request.send();
  }();

  if (!made.ok()) {
    debugf("  making a window failed with %ld.\n", static_cast<long>(made.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Channel window = made.handles.window.take();
  desktop::base::rpc::Client transport(executor, std::move(window),
                                       desktop::rpc::Window::kInterfaceId);
  desktop::rpc::Window::Client client(transport);
  transport.start();

  // Generation zero means nothing received yet, so this requests the current state. A placed window
  // is on a later generation, so this is answered immediately.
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

  // The compositor takes its scale from system.display.scale, so the settings say what the window
  // should get. Read the way the compositor reads it, so this checks the compositor rather than
  // duplicating the number.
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

  // How much of the screen a window gets depends on the tiling and what else is open (the Terminal
  // has its own window). What holds regardless is that this is a real tile: its frame fits on the
  // display and is no smaller than a frame can be dragged to.
  desktop::compositor::Frame frame(scale);
  auto around =
      frame.around({frame.border(), frame.border() + frame.caption(), pixelWidth, pixelHeight});

  if (around.empty() || around.width > displayWidth || around.height > displayHeight ||
      around.width < frame.minimumWidth() || around.height < frame.minimumHeight()) {
    desktop::base::logError("A %ux%u window is not a tile of a %ux%u screen at %u/120.", width,
                            height, displayWidth, displayHeight, scale);
    ++failures;
  }

  // A zero-sized buffer is not a buffer.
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
  auto extent = static_cast<size_t>(stride) * pixelHeight;
  auto firstBuffer = first.results().getBuffer();
  desktop::base::Pageset pages(first.handles.pages.release());

  if (stride < pixelWidth * 4 || pages.size() < extent) {
    debugf("  a %u byte stride and %zu bytes for %ux%u, which does not hold it.\n", stride,
           pages.size(), pixelWidth, pixelHeight);
    ++failures;
    transport.stop();
    executor.stop();
    co_return;
  }

  auto reservation = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  auto *base = reinterpret_cast<uint8_t *>(
      reservation.map(pages, extent, desktop::MemoryPermissions::kReadWrite,
                      desktop::MemoryCache::kWriteBack, 0, reservation.start()));

  // Four quadrants, as in useDisplay: easy to judge by eye, and a wrong stride cannot produce them.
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

  // A second buffer, and a frame that replaces the first with it. Committing it returns the first
  // buffer to the client to draw into again.
  auto second = co_await take(pixelWidth, pixelHeight);
  if (!second.ok()) {
    debugf("  acquiring a second buffer failed with %ld.\n", static_cast<long>(second.status()));
    ++failures;
    transport.stop();
    executor.stop();
    co_return;
  }

  auto secondBuffer = second.results().getBuffer();
  desktop::base::Pageset secondPages(second.handles.pages.release());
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

  // The buffer on the screen cannot be released, since nothing would replace it.
  auto held = co_await [&] {
    auto request = client.releaseRequest();
    request.setBuffer(secondBuffer);
    return request.send();
  }();

  if (held.ok() || held.status() != desktop::SystemCallError::kNotReady) {
    debugf("  the buffer on the screen was given up.\n");
    ++failures;
  }

  // The buffer it replaced can.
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

  // A buffer this window does not own can be neither shown nor released.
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

// The brightness the compositor owns. A display without a backlight, as under QEMU, refuses both
// calls with kNoCall. One with a backlight follows a change through the generation, refuses a
// value that is not a number, and is put back where it was. How bright the panel is is not read.
static desktop::base::Task brightnessCaller(desktop::base::Executor &executor,
                                            desktop::rpc::Compositor::Client &compositor,
                                            int &failures) {
  auto set = [&](double percent) {
    auto request = compositor.setBrightnessRequest();
    request.setPercent(percent);
    return request.send();
  };
  auto read = [&](uint32_t since) {
    auto request = compositor.brightnessRequest();
    request.setSince(since);
    return request.send();
  };

  auto first = co_await read(0);
  if (!first.ok()) {
    auto refused = co_await set(50);
    if ((first.status() != desktop::SystemCallError::kNoCall) ||
        (refused.status() != desktop::SystemCallError::kNoCall)) {
      debugf("  asking for the brightness failed with %ld and setting it with %ld, where a "
             "display without a backlight answers kNoCall to both.\n",
             static_cast<long>(first.status()), static_cast<long>(refused.status()));
      ++failures;
    }
    executor.stop();
    co_return;
  }

  auto was = first.results().getPercent();
  auto generation = first.results().getGeneration();
  debugf("  the brightness is %g%%.\n", was);
  auto target = (was >= 50) ? was - 25 : was + 25;
  auto changed = co_await set(target);
  auto followed = co_await read(generation);
  if (!changed.ok() || !followed.ok() || (followed.results().getPercent() != target) ||
      (followed.results().getGeneration() == generation)) {
    debugf("  setting the brightness to %g%% said %ld, and following it said %ld with %g%%.\n",
           target, static_cast<long>(changed.status()), static_cast<long>(followed.status()),
           followed.ok() ? followed.results().getPercent() : 0.0);
    ++failures;
  }

  auto invalid = co_await set(NAN);
  if (invalid.status() != desktop::SystemCallError::kInvalid) {
    debugf("  setting the brightness to NaN said %ld, not kInvalid.\n",
           static_cast<long>(invalid.status()));
    ++failures;
  }

  if (auto restored = co_await set(was); !restored.ok()) {
    debugf("  putting the brightness back said %ld.\n", static_cast<long>(restored.status()));
    ++failures;
  }
  executor.stop();
}

// Makes a window and stops the executor, which is how a caller that is not a coroutine gets one.
static desktop::base::Task makeWindow(desktop::base::Executor &executor,
                                      desktop::rpc::Compositor::Client &compositor,
                                      const char *title, desktop::ChannelHandle &found,
                                      int &failures) {
  auto request = compositor.createWindowRequest();
  request.setTitle(title);
  request.handles.payer =
      desktop::base::ProcessRef(desktop::kCurrentProcess)
          .duplicate(desktop::ProcessRights::kCharge | desktop::ProcessRights::kTransfer);

  auto made = co_await request.send();
  if (made.ok()) {
    found = made.handles.window.release();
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

// Deliberately left outstanding: a configure for the window's current generation is answered only
// when something changes.
static desktop::base::Task watchConfiguration(desktop::rpc::Window::Client &client, uint32_t since,
                                              bool &answered) {
  auto request = client.configureRequest();
  request.setSince(since);
  (void)co_await request.send();
  answered = true;
}

// Paints the bar and the launcher, then the Wi-Fi picker after a scan and its connection dialog
// when the simulator is available. Control editing is checked on the host; this covers service
// watches, popup/dialog transport, and closing with those watches outstanding.
static desktop::base::Async<bool> shellSmoke(desktop::base::Executor &executor,
                                             desktop::rpc::Loader::Client &loader,
                                             const char *mode) {
  auto request = loader.launchRequest();
  request.setName("Shell");
  auto arguments = request.initArguments(2);
  arguments.set(0, "Shell");
  arguments.set(1, mode);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching the shell failed with %ld.\n", static_cast<long>(launched.status()));
    co_return false;
  }

  desktop::base::Process shell = launched.handles.process.take();
  auto ended = co_await desktop::base::Awaitable(executor, shell.handle());
  if (ended != desktop::SystemCallError::kSuccess) {
    debugf("  waiting for the shell failed with %ld.\n", static_cast<long>(ended));
    co_return false;
  }

  long code = -1;
  try {
    code = shell.exitCode();
  } catch (const std::exception &thrown) {
    debugf("  reading the shell's exit code failed: %s\n", thrown.what());
  }

  if (code != 0) {
    desktop::base::logError("The shell's smoke run exited with %ld.", code);
  }
  co_return code == 0;
}

static int useShell() {
  debugf("Drawing the desktop bar and shell controls:\n");

  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();

  executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Loader::Client &loader,
                    int &failures) -> desktop::base::Task {
    if (!co_await shellSmoke(executor, loader, "--smoke")) {
      ++failures;
    }
    if (desktop::base::commandLineOption("wirelesstest") &&
        !co_await shellSmoke(executor, loader, "--smoke-wireless")) {
      ++failures;
    }
    executor.stop();
  }(executor, loader, failures));
  executor.run();
  transport.stop();

  transport.close();
  return failures;
}

// An overlay is a window that chooses its own place and does not affect the layout of others.
//
// Checks that the requested rectangle is granted, that one larger than the screen is clamped rather
// than refused, that a tiled window beside it is configured as though the overlay were absent, and
// that setGeometry is refused on a window that is not an overlay. Drawing and input are checked on
// the build machine. See services/windows.md.
static desktop::base::Task overlayCaller(desktop::base::Executor &executor,
                                         desktop::rpc::Compositor::Client &compositor,
                                         uint32_t displayWidth, uint32_t displayHeight,
                                         int &failures) {
  auto make = [&compositor](const char *title,
                            ::WindowRole role) -> desktop::base::Async<desktop::ChannelHandle> {
    auto request = compositor.createWindowRequest();
    request.setTitle(title);
    request.setRole(role);
    request.handles.payer =
        desktop::base::ProcessRef(desktop::kCurrentProcess)
            .duplicate(desktop::ProcessRights::kCharge | desktop::ProcessRights::kTransfer);

    auto made = co_await request.send();
    co_return made.ok() ? made.handles.window.release() : desktop::ChannelHandle();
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
  desktop::base::rpc::Client tiledTransport(executor, std::move(tiled),
                                            desktop::rpc::Window::kInterfaceId);
  desktop::base::rpc::Client overlayTransport(executor, std::move(overlay),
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

  // The tiled window alone on the screen, which it must still be afterwards.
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

  // The tiled window is laid out as though the overlay were absent, since overlays are not part of
  // the layout.
  auto after = co_await configuration(tiledClient);
  if (after != before) {
    debugf("  the tiled window changed from %ux%u to %ux%u when an overlay was placed.\n",
           before.first, before.second, after.first, after.second);
    ++failures;
  }

  // Clamped to the screen rather than refused.
  auto oversized = co_await place(0, 0, displayWidth * 2, displayHeight * 2);
  if (oversized.empty() || (oversized.width > displayWidth) || (oversized.height > displayHeight)) {
    debugf("  an overlay larger than the screen came back as %ux%u on a %ux%u screen.\n",
           oversized.width, oversized.height, displayWidth, displayHeight);
    ++failures;
  }

  // A tiled window cannot choose its own place.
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

  // The current screen size, read from the display. The compositor lays windows out on this, so the
  // window's size must agree with it.
  uint32_t displayWidth = 0;
  uint32_t displayHeight = 0;

  {
    desktop::base::Channel devices;
    if (auto status = openService("devices", devices);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  opening \"devices\" failed with %ld.\n", static_cast<long>(status));
      return 1;
    }

    desktop::base::Channel device;
    {
      desktop::base::rpc::Client transport(executor, std::move(devices),
                                           desktop::rpc::DeviceRegistry::kInterfaceId);
      desktop::rpc::DeviceRegistry::Client registry(transport);
      transport.start();
      executor.spawn(openDevice(executor, registry, "display/0", device, failures));
      executor.run();
      transport.stop();
    }

    if (!device.valid()) {
      debugf("  nothing answers to display/0, and the build gives both machines one.\n");
      return 1;
    }

    desktop::base::rpc::Client transport(executor, std::move(device),
                                         desktop::rpc::Display::kInterfaceId);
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
    transport.close();
  }

  if (!displayWidth || !displayHeight) {
    debugf("  the display reported no mode to lay a window out on.\n");
    return 1;
  }

  desktop::base::Channel channel;
  if (auto status = openService("windows", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"windows\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  {
    desktop::base::rpc::Client transport(executor, std::move(channel),
                                         desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client compositor(transport);
    transport.start();
    executor.spawn(windowCaller(executor, compositor, displayWidth, displayHeight, failures));
    executor.run();
    executor.spawn(brightnessCaller(executor, compositor, failures));
    executor.run();
    transport.stop();
  }

  {
    desktop::base::Channel overlays;
    if (auto status = openService("windows", overlays);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  opening \"windows\" for the overlay case failed with %ld.\n",
             static_cast<long>(status));
      return failures + 1;
    }

    desktop::base::rpc::Client transport(executor, std::move(overlays),
                                         desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client compositor(transport);
    transport.start();
    executor.spawn(overlayCaller(executor, compositor, displayWidth, displayHeight, failures));
    executor.run();
    transport.close();
  }

  // A configure for the window's current generation stays pending, so a client cannot miss a change
  // made while it was drawing.
  //
  // This is outside the coroutine above because the call is never answered: stopping a transport
  // wakes its waiters, and what they touch must still exist when the executor next runs. This
  // function's locals do; a finished coroutine's do not.
  {
    desktop::base::Channel watched;
    if (auto status = openService("windows", watched);
        status != desktop::SystemCallError::kSuccess) {
      debugf("  opening \"windows\" a second time failed with %ld.\n", static_cast<long>(status));
      return failures + 1;
    }

    desktop::base::rpc::Client compositorTransport(executor, std::move(watched),
                                                   desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client compositor(compositorTransport);
    compositorTransport.start();

    desktop::ChannelHandle windowChannel;
    executor.spawn(makeWindow(executor, compositor, "Test watcher", windowChannel, failures));
    executor.run();

    if (!windowChannel.isValid()) {
      compositorTransport.close();
      return failures + 1;
    }

    desktop::base::Channel window{desktop::base::ChannelRef(windowChannel)};
    desktop::base::rpc::Client windowTransport(executor, std::move(window),
                                               desktop::rpc::Window::kInterfaceId);
    desktop::rpc::Window::Client client(windowTransport);
    windowTransport.start();

    uint32_t generation = 0;
    executor.spawn(askConfiguration(executor, client, 0, generation, failures));
    executor.run();

    auto answered = false;
    executor.spawn(watchConfiguration(client, generation, answered));

    // A later round trip, to show the connection is still answering.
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

    // Release the outstanding call while everything it refers to still exists. Stopping the
    // transport queues its resumption rather than running it.
    windowTransport.stop();
    compositorTransport.stop();
    executor.drain();
  }

  // Exercise libwindow through the compositor too. It opens its own connection, so it is a second
  // client, which also checks that two clients are composited at once.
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

    // Choosing a cursor by name from the compositor's Cursors set: every name the build generated
    // is accepted, the empty name is the arrow, and an unknown name is refused.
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
      // A picture of the client's, an empty one that hides the cursor, and refusals of a hotspot
      // outside it and a picture over the size limit.
      std::vector<uint32_t> picture(16 * 16, 0xff000000);
      cursors &= co_await window.setCursorImage(picture, 16, 16, 3, 4, 240);
      cursors &= co_await window.setCursorImage({}, 0, 0, 0, 0, 120);
      cursors &= !co_await window.setCursorImage(picture, 16, 16, 16, 0, 120);
      std::vector<uint32_t> large(200 * 200, 0);
      cursors &= !co_await window.setCursorImage(large, 200, 200, 0, 0, 120);
      cursors &= co_await window.setCursor("");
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

// Microseconds or pixels, sorted in place, as "min / median / max".
static std::string spread(std::vector<uint64_t> &values) {
  if (values.empty()) {
    return "none";
  }
  std::sort(values.begin(), values.end());
  char text[96];
  snprintf(text, sizeof(text), "%llu / %llu / %llu",
           static_cast<unsigned long long>(values.front()),
           static_cast<unsigned long long>(values[values.size() / 2]),
           static_cast<unsigned long long>(values.back()));
  return text;
}

// One of the compositor's recorded passes. See Compositor.passes.
struct RecordedPass {
  uint64_t sequence = 0;
  uint64_t composite = 0;
  uint64_t present = 0;
  uint64_t rectangles = 0;
  uint64_t pixels = 0;
  uint64_t gpu = 0;
};

// The compositor's recorded passes after `since`.
static desktop::base::Task readPasses(desktop::base::Executor &executor,
                                      desktop::rpc::Compositor::Client &compositor, uint64_t since,
                                      std::vector<RecordedPass> &passes, bool &read) {
  auto request = compositor.passesRequest();
  request.setSince(since);
  auto answer = co_await request.send();
  read = answer.ok();
  passes.clear();
  if (read) {
    for (auto pass : answer.results().getPasses()) {
      passes.push_back({pass.getSequence(), pass.getCompositeMicroseconds(),
                        pass.getPresentMicroseconds(), pass.getRectangles(), pass.getPixels(),
                        pass.getGpuMicroseconds()});
    }
  }
  executor.stop();
}

// A dialog: opened from a window, sized as it asks, focused in place of its parent, and refused to
// an overlay. A tiled window's size is kept for when it floats. See services/windows.md.
static int useDialogs() {
  debugf("Opening a dialog:\n");
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::window::Window parent(executor);
  desktop::window::Window dialog(executor);
  desktop::window::Window menu(executor);
  desktop::window::Window refused(executor);

  executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &parent,
                    desktop::window::Window &dialog, desktop::window::Window &menu,
                    desktop::window::Window &refused, int &failures) -> desktop::base::Task {
    auto fail = [&failures](const char *what) {
      debugf("  %s\n", what);
      ++failures;
    };

    if (!co_await parent.open("Dialog parent")) {
      fail("the parent window did not open.");
      executor.stop();
      co_return;
    }

    // A tiled window keeps a size for when it floats, without changing size now.
    auto before = parent.configuration();
    uint32_t width = 0;
    uint32_t height = 0;
    if (!co_await parent.setSize(400, 300, &width, &height) || width != 400 || height != 300) {
      fail("a tiled window's floating size was not kept as asked.");
    }
    if (parent.configuration().width != before.width) {
      fail("keeping a floating size resized a tiled window.");
    }

    if (!co_await parent.openDialog(dialog, "Dialog")) {
      fail("the dialog did not open.");
      executor.stop();
      co_return;
    }

    if (!co_await dialog.setSize(300, 150, &width, &height) || width != 300 || height != 150) {
      fail("the dialog was not granted the size it asked for.");
    }
    if (!co_await dialog.reconfigured() || dialog.configuration().width != 300 ||
        dialog.configuration().height != 150) {
      fail("the dialog was not configured at the size it was granted.");
    }

    // Focus went to the dialog, from the parent it opened over.
    std::vector<desktop::window::Event> events;
    auto has = [&events](desktop::window::Input kind) {
      return std::ranges::any_of(events, [kind](const auto &event) { return event.kind == kind; });
    };
    if (!co_await dialog.input(events) || !has(desktop::window::Input::kFocused)) {
      fail("the dialog was not focused.");
    }
    events.clear();
    if (!co_await parent.input(events) || !has(desktop::window::Input::kUnfocused)) {
      fail("the parent kept focus beside its dialog.");
    }

    // Overlays have no dialogs, and no floating size.
    if (!co_await menu.open("Not a parent", desktop::window::Role::kOverlay)) {
      fail("the overlay did not open.");
    } else {
      if (co_await menu.openDialog(refused, "Refused")) {
        fail("an overlay opened a dialog.");
      }
      if (co_await menu.setSize(100, 100)) {
        fail("an overlay was given a floating size.");
      }
    }
    executor.stop();
  }(executor, parent, dialog, menu, refused, failures));
  executor.run();

  for (auto *window : {&refused, &menu, &dialog, &parent}) {
    window->stop();
  }
  executor.drain();
  for (auto *window : {&refused, &menu, &dialog, &parent}) {
    window->close();
  }
  return failures;
}

// Clipboard access uses the Window capability and persists independently of its writer.
static int useClipboard() {
  debugf("Sharing clipboard text:\n");
  desktop::base::Executor executor;
  desktop::window::Window first(executor), second(executor);
  int failures = 0;
  executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &first,
                    desktop::window::Window &second, int &failures) -> desktop::base::Task {
    auto check = [&](bool result, const char *what) {
      if (!result) {
        debugf("  %s\n", what);
        ++failures;
      }
    };
    if (!co_await first.open("Clipboard writer") || !co_await second.open("Clipboard reader")) {
      check(false, "clipboard windows did not open");
      executor.stop();
      co_return;
    }
    std::string original, read;
    check(co_await first.readClipboard(original), "read initial clipboard");
    std::string text(desktop::window::kMaximumClipboardBytes, 'a');
    text.replace(0, 6, "text\n\t");
    check(co_await first.writeClipboard(text), "write maximum clipboard payload");
    check(co_await second.readClipboard(read) && read == text,
          "another window reads the same bytes");
    first.stop();
    check(co_await second.readClipboard(read) && read == text,
          "writer closure preserves clipboard text");
    check(!co_await second.writeClipboard(
              std::string(desktop::window::kMaximumClipboardBytes + 1, 'x')),
          "oversized clipboard payload is refused");
    check(co_await second.writeClipboard(original), "restore session clipboard");
    executor.stop();
  }(executor, first, second, failures));
  executor.run();
  first.stop();
  second.stop();
  executor.drain();
  first.close();
  second.close();
  return failures;
}

// HUD surfaces: only the panel opens them, the compositor places them, an interactive one takes
// focus and gives it back to the window that had it, a passive one takes none, and they close with
// the panel. Drawing over fullscreen windows is the compositor's visible() rule; placement is
// checked on the build machine too. See services/windows.md, HUD surfaces.
static int useHud() {
  debugf("Opening HUD surfaces:\n");
  using desktop::window::HudPlacement;
  using desktop::window::Input;
  using desktop::window::PopupArea;
  using desktop::window::Role;
  using desktop::window::Window;
  desktop::base::Executor executor;
  Window panel(executor), tiled(executor), launcher(executor), notification(executor),
      refused(executor);
  int failures = 0;
  executor.spawn([](desktop::base::Executor &executor, Window &panel, Window &tiled,
                    Window &launcher, Window &notification, Window &refused,
                    int &failures) -> desktop::base::Task {
    auto check = [&](bool held, const char *what) {
      if (!held) {
        desktop::base::logError("HUD surfaces: %s", what);
        ++failures;
      }
    };
    std::vector<desktop::window::Event> events;
    auto has = [&](Input kind) {
      return std::ranges::any_of(events, [kind](const auto &event) { return event.kind == kind; });
    };
    auto waitFor = [&](Window &window, Input kind) -> desktop::base::Async<bool> {
      while (co_await window.input(events)) {
        if (has(kind)) {
          co_return true;
        }
      }
      co_return false;
    };

    // The panel first, so the tiled window opened after it has focus.
    if (!co_await panel.open("HUD panel", Role::kPanel) || !co_await tiled.open("HUD neighbour")) {
      check(false, "the panel or its neighbour did not open");
      executor.stop();
      co_return;
    }
    check(co_await waitFor(tiled, Input::kFocused), "the neighbour starts focused");
    auto screen = panel.configuration().width;

    check(!co_await tiled.openHud(refused, 300, 200, HudPlacement::kLauncher, true),
          "a window that is not the panel cannot open a HUD surface");
    check(!co_await panel.openHud(refused, 0, 200, HudPlacement::kLauncher, true),
          "a zero-size HUD surface is refused");

    PopupArea granted;
    if (!co_await panel.openHud(launcher, 300, 200, HudPlacement::kLauncher, true, &granted)) {
      check(false, "the panel could not open an interactive HUD surface");
      executor.stop();
      co_return;
    }
    check(granted.width == 300 && granted.height == 200 &&
              granted.x == int32_t((screen - 300) / 2) && granted.y >= 29 + 8,
          "the launcher is centered below the panel");
    check(co_await waitFor(launcher, Input::kFocused), "an interactive HUD surface takes focus");
    check(co_await waitFor(tiled, Input::kUnfocused), "the neighbour yields focus to it");
    uint32_t width = 0, height = 0;
    check(co_await launcher.setSize(300, 120, &width, &height) && width == 300 && height == 120,
          "a HUD surface takes a new size");
    check(co_await launcher.reconfigured() && launcher.configuration().height == 120,
          "the new size is configured");
    check(!co_await launcher.setGeometry(0, 0, 10, 10),
          "a HUD surface is not placed by its client");
    launcher.close();
    check(co_await waitFor(tiled, Input::kFocused),
          "closing an interactive HUD surface gives focus back");

    if (co_await panel.openHud(notification, 200, 60, HudPlacement::kNotification, false,
                               &granted)) {
      check(granted.x + 200 + 8 == int32_t(screen) && granted.y == 29 + 8,
            "a notification is at the right, under the panel");
      check(co_await tiled.setKeyboardCapture(true),
            "a passive HUD surface leaves focus where it was");
      check(co_await tiled.setKeyboardCapture(false), "keyboard capture releases");
      notification.close();
    } else {
      check(false, "the panel could not open a passive HUD surface");
    }

    if (co_await panel.openHud(launcher, 300, 200, HudPlacement::kLauncher, true)) {
      panel.close();
      check(co_await waitFor(launcher, Input::kClose), "a HUD surface closes with the panel");
      launcher.close();
    } else {
      check(false, "the panel could not open a HUD surface again");
    }
    tiled.close();
    executor.stop();
  }(executor, panel, tiled, launcher, notification, refused, failures));
  executor.run();
  for (auto *window : {&refused, &notification, &launcher, &tiled, &panel}) {
    window->stop();
  }
  executor.drain();
  for (auto *window : {&refused, &notification, &launcher, &tiled, &panel}) {
    window->close();
  }
  return failures;
}

// A window's menu: placed below its caption icon, resized and placed again, replacing the window's
// other popup, and refused to an overlay and an unfocused window. The keys and the icon that ask
// for it are the compositor's and are tested on the build machine.
static int useMenus() {
  debugf("Opening window menus:\n");
  using desktop::window::Input;
  using desktop::window::PopupArea;
  using desktop::window::Role;
  using desktop::window::Window;
  desktop::base::Executor executor;
  Window owner(executor), other(executor), menu(executor), second(executor), refused(executor);
  int failures = 0;
  executor.spawn([](desktop::base::Executor &executor, Window &owner, Window &other, Window &menu,
                    Window &second, Window &refused, int &failures) -> desktop::base::Task {
    auto check = [&](bool held, const char *what) {
      if (!held) {
        desktop::base::logError("Window menus: %s", what);
        ++failures;
      }
    };
    std::vector<desktop::window::Event> events;
    auto waitFor = [&](Window &window, Input kind) -> desktop::base::Async<bool> {
      while (co_await window.input(events)) {
        if (std::ranges::any_of(events, [kind](const auto &event) { return event.kind == kind; })) {
          co_return true;
        }
      }
      co_return false;
    };

    if (!co_await other.open("Menu neighbour") || !co_await owner.open("Menu owner")) {
      check(false, "the windows did not open");
      executor.stop();
      co_return;
    }
    check(co_await waitFor(owner, Input::kFocused), "the owner starts focused");
    check(!co_await other.openMenu(refused, 200, 100), "an unfocused window cannot open its menu");
    check(!co_await owner.openMenu(refused, 0, 100), "a zero-size menu is refused");

    PopupArea granted;
    if (!co_await owner.openMenu(menu, 200, 100, &granted)) {
      check(false, "the owner could not open its menu");
      executor.stop();
      co_return;
    }
    // The owner opened as the second tab of its neighbour's stack, so its icon is two units into
    // the second half of the caption, whose bottom is the content's top.
    auto half = int32_t(owner.configuration().width / 2);
    if (granted.y != 0 || granted.x < half - 1 || granted.x > half + 4 || granted.width != 200 ||
        granted.height != 100) {
      desktop::base::logError("Window menus: granted %d,%d %ux%u in a window %u wide", granted.x,
                              granted.y, granted.width, granted.height,
                              owner.configuration().width);
      check(false, "the menu hangs below its own tab's caption icon");
    }
    check(co_await waitFor(menu, Input::kFocused), "the menu takes focus");
    check(menu.configuration().width == 200 && menu.configuration().height == 100,
          "it is configured at the size it opened at");
    check(!co_await menu.openMenu(refused, 100, 100), "a menu has no menu of its own");
    uint32_t width = 0, height = 0;
    check(co_await menu.setSize(200, 160, &width, &height) && width == 200 && height == 160,
          "a menu takes a new size");
    check(co_await menu.reconfigured() && menu.configuration().height == 160,
          "the new size is configured");
    check(!co_await menu.setGeometry(0, 0, 10, 10), "a menu is not placed by its client");

    if (co_await owner.openMenu(second, 200, 100)) {
      check(co_await waitFor(menu, Input::kClose), "a second menu closes the first");
      second.close();
      check(co_await waitFor(owner, Input::kFocused), "closing the menu gives focus back");
    } else {
      check(false, "the owner could not open its menu again");
    }
    menu.close();
    owner.close();
    other.close();
    executor.stop();
  }(executor, owner, other, menu, second, refused, failures));
  executor.run();
  for (auto *window : {&refused, &second, &menu, &owner, &other}) {
    window->stop();
  }
  executor.drain();
  for (auto *window : {&refused, &second, &menu, &owner, &other}) {
    window->close();
  }
  return failures;
}

// An application's menu over a window that draws itself: a menu request opens it and another
// closes it, one from a press that closed it leaves it closed, choosing a row runs its action and
// closes it, and stopping leaves nothing behind.
static int useApplicationMenu() {
  debugf("Showing an application menu:\n");
  using desktop::window::Event;
  using desktop::window::Input;
  using desktop::window::Window;
  namespace launcher = desktop::ui::launcher;
  desktop::base::Executor executor;
  Window owner(executor);
  desktop::ui::Appearance appearance;
  launcher::ApplicationMenu menu(executor, owner, appearance, {});
  int failures = 0, chosen = 0;
  launcher::Item root;
  root.kind = launcher::Item::Kind::kMenu;
  launcher::Item item;
  item.name = "Settings";
  item.identity = "settings";
  item.shortcut = "Super+,";
  item.run = [&chosen] { ++chosen; };
  root.children.push_back(std::move(item));
  menu.setRoot(std::move(root));
  executor.spawn([](desktop::base::Executor &executor, Window &owner,
                    launcher::ApplicationMenu &menu, int &chosen,
                    int &failures) -> desktop::base::Task {
    auto check = [&](bool held, const char *what) {
      if (!held) {
        desktop::base::logError("Application menu: %s", what);
        ++failures;
      }
    };
    // Waits for the menu's window to present, or to have gone, reading the owner's input meanwhile
    // as an application would.
    std::vector<Event> events;
    auto settle = [&](bool shown) -> desktop::base::Async<bool> {
      for (int turn = 0; turn < 200; ++turn) {
        auto *host = menu.host();
        if (shown ? host && host->frames() > 0 : menu.idle()) {
          co_return true;
        }
        auto timer = desktop::base::Timer::create();
        timer.setAfter(std::chrono::microseconds(10000));
        (void)co_await desktop::base::Awaitable(executor, timer.handle());
      }
      co_return false;
    };
    if (!co_await owner.open("Application menu owner")) {
      check(false, "the owner did not open");
      executor.stop();
      co_return;
    }
    while (co_await owner.input(events) &&
           std::ranges::none_of(events, [](const Event &e) { return e.kind == Input::kFocused; })) {
    }

    Event request;
    request.kind = Input::kMenu;
    check(menu.accept(request), "a menu request is the menu's");
    check(co_await settle(true), "it opens and draws");
    check(menu.accept(request) && co_await settle(false), "another closes it");

    Event dismissing = request;
    dismissing.dismissedPopup = true;
    check(menu.accept(dismissing) && !menu.shown(),
          "one from a press that closed it does not open it");
    Event key;
    key.kind = Input::kKey;
    check(!menu.accept(key), "other events are the owner's");

    menu.accept(request);
    if (co_await settle(true)) {
      check(menu.host()->tree().act("row-0", desktop::ui::Act::Activate), "a row can be chosen");
      check(chosen == 1, "choosing runs its action");
      check(co_await settle(false), "and closes the menu");
    } else {
      check(false, "it does not open again");
    }
    owner.close();
    executor.stop();
  }(executor, owner, menu, chosen, failures));
  executor.run();
  menu.stop();
  owner.stop();
  executor.drain();
  if (!menu.idle()) {
    desktop::base::logError("Application menu: stopping leaves its window behind");
    ++failures;
  }
  owner.close();
  return failures;
}

// Owner-relative popup placement, focus, dismissal, and the shared combo host's shutdown.
static int usePopups() {
  debugf("Opening anchored popups:\n");
  using desktop::window::Input;
  using desktop::window::PopupArea;
  using desktop::window::Window;
  desktop::base::Executor executor;
  Window parent(executor), popup(executor), replacement(executor), dialog(executor),
      refused(executor);
  int failures = 0;
  executor.spawn([](desktop::base::Executor &executor, Window &parent, Window &popup,
                    Window &replacement, Window &dialog, Window &refused,
                    int &failures) -> desktop::base::Task {
    auto check = [&](bool held, const char *what) {
      if (!held) {
        desktop::base::logError("Popups: %s", what);
        ++failures;
      }
    };
    std::vector<desktop::window::Event> events;
    auto has = [&](Input kind) {
      return std::ranges::any_of(events, [kind](const auto &event) { return event.kind == kind; });
    };
    auto waitFor = [&](Window &window, Input kind) -> desktop::base::Async<bool> {
      while (co_await window.input(events)) {
        if (has(kind)) {
          co_return true;
        }
      }
      co_return false;
    };
    if (!co_await parent.open("Popup owner")) {
      check(false, "popup owner did not open");
      executor.stop();
      co_return;
    }
    check(co_await waitFor(parent, Input::kFocused), "owner starts focused");
    auto config = parent.configuration();
    PopupArea anchor{int32_t(config.width) - 10, int32_t(config.height) - 22, 10, 22};
    PopupArea granted;
    if (!co_await parent.openPopup(popup, anchor, 100, 80, &granted)) {
      check(false, "anchored popup did not open");
      executor.stop();
      co_return;
    }
    check(granted.width == 100 && granted.height == 80 && granted.y + 80 <= anchor.y,
          "a popup near the bottom opens above its anchor");
    check(granted.x < anchor.x, "a popup near the right edge moves horizontally to fit");
    check(popup.configuration().width == granted.width &&
              popup.configuration().height == granted.height,
          "popup configuration agrees with placement");
    check(co_await waitFor(popup, Input::kFocused), "popup receives keyboard focus");
    check(co_await waitFor(parent, Input::kUnfocused), "owner yields keyboard focus to popup");
    check(!co_await popup.setGeometry(0, 0, 10, 10), "owned popup cannot independently reposition");
    check(!co_await popup.openPopup(refused, {0, 0, 10, 10}, 40, 40),
          "overlay cannot own another popup");
    check(co_await parent.openPopup(replacement, {8, 8, 40, 22}, 100, 80),
          "owner replaces an existing popup");
    check(co_await waitFor(popup, Input::kClose), "replacement dismisses previous popup");
    popup.close();
    check(co_await waitFor(replacement, Input::kFocused), "replacement takes focus");
    replacement.close();
    check(co_await waitFor(parent, Input::kFocused),
          "closing the focused popup restores owner focus");
    check(!co_await parent.openPopup(refused, {0, int32_t(config.height) + 1, 20, 20}, 40, 40),
          "anchor outside owner content is refused");
    check(!co_await parent.openPopup(refused, {0, 0, 20, 20}, 0, 40), "zero-size popup is refused");
    if (!co_await parent.openDialog(dialog, "Combo owner")) {
      check(false, "combo owner dialog did not open");
      executor.stop();
      co_return;
    }
    check(co_await dialog.setSize(200, 50) && co_await dialog.reconfigured(),
          "combo owner is sized");
    check(co_await waitFor(dialog, Input::kFocused), "combo owner starts focused");
    check(co_await dialog.openPopup(popup, {8, 8, 100, 22}, 100, 74), "dialog owns a popup");
    check(co_await dialog.setSize(240, 80), "owner resizes while popup is open");
    check(co_await waitFor(popup, Input::kClose), "owner placement change dismisses its popup");
    popup.close();
    check(co_await waitFor(dialog, Input::kFocused), "resized owner regains focus");
    check(co_await dialog.reconfigured(), "resized owner configuration arrives");
    check(!co_await parent.openPopup(refused, {8, 8, 20, 20}, 100, 28),
          "an unfocused owner cannot open an interactive popup");
    check(co_await parent.openPopup(popup, {8, 8, 20, 20}, 100, 28, nullptr, true),
          "a visible unfocused owner can open a tooltip");
    check(co_await dialog.setRelativePointer(true), "a tooltip preserves another window's focus");
    check(co_await dialog.setRelativePointer(false),
          "pointer capture releases after tooltip check");
    check(!co_await parent.setKeyboardCapture(true),
          "an unfocused window cannot take the keyboard");
    check(co_await dialog.setKeyboardCapture(true), "the focused dialog can");
    check(co_await waitFor(dialog, Input::kKeyboardCaptureChanged),
          "keyboard capture is reported on input");
    check(co_await dialog.setKeyboardCapture(false), "keyboard capture releases");
    check(co_await dialog.openPopup(replacement, {8, 8, 20, 20}, 100, 28, nullptr, true),
          "a focused owner can open a tooltip");
    check(co_await dialog.openPopup(refused, {8, 8, 20, 20}, 100, 28, nullptr, true),
          "a tooltip replaces its owner's previous tooltip");
    check(co_await waitFor(replacement, Input::kClose), "replaced tooltip receives closure");
    for (auto *tip : {&popup, &replacement, &refused}) {
      tip->close();
    }
    // A window host shows a control's overlay in a popup it opens for it: the combo box's list, the
    // color picker's panel and a text field's menu. It claims the overlay before the popup opens,
    // gives it the area the popup was granted, passes the popup's input back to the tree, carries
    // out the menu's clipboard edits, and closes the popup with the overlay.
    desktop::ui::State<std::string> value("First");
    desktop::ui::Tree tree;
    {
      struct Signal {
        desktop::base::Executor &executor;
        bool ready = false;
        std::coroutine_handle<> waiter;
        bool await_ready() const { return ready; }
        void await_suspend(std::coroutine_handle<> next) { waiter = next; }
        void await_resume() { ready = false; }
        void set() {
          ready = true;
          if (waiter) {
            executor.ready(std::exchange(waiter, {}));
          }
        }
      } drawn{executor}, idle{executor};
      auto until = [&](auto done) -> desktop::base::Async<bool> {
        auto timer = desktop::base::Timer::create();
        for (int tries = 0; tries < 500 && !done(); ++tries) {
          timer.setAfter(std::chrono::microseconds(10000));
          (void)co_await desktop::base::Awaitable(executor, timer.handle());
        }
        co_return done();
      };
      desktop::ui::Appearance appearance;
      desktop::ui::Fonts fonts;
      desktop::ui::Pictures pictures;
      check(fonts.open(appearance), "the overlay host test opens the UI font");
      desktop::ui::State<std::string> text("Selected text"), color("#336699");
      auto view = [&] {
        return desktop::ui::column(
            "root",
            {desktop::ui::comboBox("combo", {"First", "Second", "Third", "Fourth"}, value.bind()),
             desktop::ui::colorPicker("color", "Color", color.bind()),
             desktop::ui::field("edit", "", text.bind(), {.compact = true})});
      };
      // Each popup takes the owner's focus and gives it back when it closes. The owner hears both
      // on its own input, which can arrive after the popup's opening or closing shows here. A
      // person's clicks and keys would come after them, so the checks wait for them too.
      int losses = 0;
      bool ownerFocused = true;
      desktop::ui::WindowHost::Options options;
      options.name = "overlay owner";
      options.idle = [&] { idle.set(); };
      options.handled = [&](const desktop::window::Event &event, bool) {
        if (event.kind == desktop::window::Input::kUnfocused) {
          ++losses;
          ownerFocused = false;
        } else if (event.kind == desktop::window::Input::kFocused) {
          ownerFocused = true;
        }
      };
      options.presented = [&] { drawn.set(); };
      desktop::ui::WindowHost host(executor, view, fonts, pictures, appearance.colors, options);
      auto opened = co_await dialog.openDialog(host.window(), "Overlay owner");
      opened = opened && co_await host.window().setSize(240, 140);
      opened = opened && co_await host.window().reconfigured();
      opened = opened && host.start();
      check(opened, "an overlay owner opens");
      if (opened) {
        co_await drawn;
        auto &shown = host.tree();
        auto handedOver = [&](int before) { return until([&] { return losses > before; }); };
        auto handedBack = [&] { return until([&] { return ownerFocused && shown.active(); }); };
        auto before = losses;
        shown.key(desktop::ui::Key::Tab);
        shown.key(desktop::ui::Key::Space);
        host.invalidate();
        check(shown.overlayHosted() && !desktop::ui::ComboBox::list(shown).shown,
              "the host claims a combo list before its popup opens");
        check(co_await until([&] { return desktop::ui::ComboBox::list(shown).shown; }) &&
                  desktop::ui::ComboBox::list(shown).count == 4,
              "the list's popup opens and the list fills the area it was granted");
        check(co_await handedOver(before), "the list's popup takes the owner's focus");
        shown.key(desktop::ui::Key::End);
        shown.key(desktop::ui::Key::Enter);
        host.invalidate();
        check(co_await until([&] { return !shown.overlayHosted(); }) && value.get() == "Fourth",
              "choosing from the list writes the binding and closes its popup");
        check(co_await handedBack(), "the list's popup gives the owner its focus back");

        before = losses;
        check(shown.act("color/swatch", desktop::ui::Act::Expand), "the color panel opens");
        host.invalidate();
        check(co_await until([&] { return desktop::ui::ColorPicker::panel(shown).shown; }),
              "the color panel opens in a popup");
        auto panel = desktop::ui::ColorPicker::panel(shown).panel;
        auto area = shown.overlayArea();
        check(panel.x == area.x && panel.y == area.y && panel.width == area.width,
              "the panel fills its popup, which may leave the window");
        check(co_await handedOver(before), "the panel's popup takes the owner's focus");
        shown.key(desktop::ui::Key::Escape);
        host.invalidate();
        check(co_await until([&] { return !shown.overlayHosted(); }), "Escape closes the panel");
        check(co_await handedBack(), "the panel's popup gives the owner its focus back");

        for (std::string_view action : {"copy", "paste"}) {
          text.set("Selected text");
          check(co_await host.window().writeClipboard("inserted\ttext\nignored"),
                "initialize context menu clipboard");
          host.invalidate();
          check(shown.act("edit", desktop::ui::Act::Focus), "the field takes focus");
          shown.key(desktop::ui::Key::SelectAll);
          auto box = shown.find("edit")->bounds;
          before = losses;
          check(shown.context(box.x + 4, box.y + 4), "a secondary press opens a text menu");
          host.invalidate();
          check(co_await until([&] { return shown.overlayArea().width > 0; }),
                "the text menu opens in a popup");
          check(co_await handedOver(before), "the text menu's popup takes the owner's focus");
          // Down selects Cut, then Copy, then Paste.
          for (int presses = action == "paste" ? 3 : 2; presses > 0; --presses) {
            shown.key(desktop::ui::Key::Down);
          }
          shown.key(desktop::ui::Key::Enter);
          host.invalidate();
          std::string copied;
          check(co_await until([&] { return !shown.overlayHosted(); }),
                "choosing from the menu closes it");
          // The paste may still be reading the clipboard when the focus comes back, and goes on.
          check(co_await handedBack(), "the text menu's popup gives the owner its focus back");
          if (action == "copy") {
            // The copy completes on its own turn; ask until it shows.
            for (int tries = 0; tries < 100 && copied != "Selected text"; ++tries) {
              (void)co_await host.window().readClipboard(copied);
            }
            check(copied == "Selected text",
                  "the menu's Copy writes the selection to the clipboard");
          } else {
            check(co_await until([&] { return text.get() == "inserted text"; }),
                  "the menu's Paste replaces the selection with the clipboard's first line");
          }
        }
      }
      host.stop();
      co_await idle;
      check(host.idle(), "an overlay owner drains its popups before resource destruction");
      host.close();
    }
    // The tooltip host drains both its delay and its rendered window without moving focus.
    for (bool pending : {true, false}) {
      struct Signal {
        desktop::base::Executor &executor;
        bool ready = false;
        std::coroutine_handle<> waiter;
        bool await_ready() const { return ready; }
        void await_suspend(std::coroutine_handle<> next) { waiter = next; }
        void await_resume() {}
        void set() {
          ready = true;
          if (waiter) {
            executor.ready(std::exchange(waiter, {}));
          }
        }
      } painted{executor}, idle{executor};
      auto label = desktop::ui::label("help", "Status");
      label.tooltip = "Help";
      tree.update(label);
      tree.layout(240, 80);
      desktop::ui::TooltipPopup host(
          executor, dialog, tree, [](std::string_view) { return desktop::ui::Rect{0, 0, 100, 28}; },
          [&](SkCanvas &canvas, std::string_view text, const desktop::window::Configuration &) {
            check(text == "Help" || text == "Changed" || text == "Next",
                  "tooltip host draws current text");
            canvas.clear(0xffeeeeee);
            painted.set();
            return true;
          },
          [&] { idle.set(); });
      desktop::window::Event event;
      event.kind = Input::kEnter;
      event.x = event.y = 10;
      host.accept(event);
      if (!pending) {
        co_await painted;
        check(co_await dialog.setRelativePointer(true), "tooltip host keeps owner keyboard focus");
        check(co_await dialog.setRelativePointer(false), "tooltip host capture check releases");
        painted.ready = false;
        label.tooltip = "Changed";
        tree.update(label);
        host.refresh();
        co_await painted;
        painted.ready = false;
        label.key = "next";
        label.tooltip = "Next";
        tree.update(label);
        host.refresh();
        co_await painted;
        check(desktop::ui::names(host.target(), "next"),
              "a tooltip replacement drains its predecessor");
        host.dismiss();
        host.dismiss();
        host.accept(event);
        check(host.target().empty(), "dismissal suppresses the same tooltip until a crossing");
      }
      host.stop();
      co_await idle;
      check(host.idle(), "tooltip host drains before resource destruction");
      check(!pending || !painted.ready, "a canceled hover delay creates no rendered tooltip");
    }
    // A window host shows the popup its view declares while the view declares it. One the
    // compositor withdraws stays closed until a declaration leaves it out. Work an action hands
    // the host rebuilds the declaration when it finishes, and keeps the host busy until it does.
    {
      struct Signal {
        desktop::base::Executor &executor;
        bool ready = false;
        std::coroutine_handle<> waiter;
        bool await_ready() const { return ready; }
        void await_suspend(std::coroutine_handle<> next) { waiter = next; }
        void await_resume() { ready = false; }
        void set() {
          ready = true;
          if (waiter) {
            executor.ready(std::exchange(waiter, {}));
          }
        }
      } drawn{executor}, dismissed{executor}, idle{executor}, gate{executor}, done{executor};
      desktop::ui::Appearance appearance;
      desktop::ui::Fonts fonts;
      desktop::ui::Pictures pictures;
      desktop::ui::Lifetime lifetime;
      check(fonts.open(appearance), "the window host test opens the UI font");
      bool declared = true;
      std::string status = "Idle";
      auto view = [&] {
        auto anchor = desktop::ui::button("anchor", "Open", {});
        if (declared) {
          auto shown = desktop::ui::popup(
              "menu", desktop::ui::menu("items", {desktop::ui::menuItem("item", "Item", {})}), 100,
              40, {lifetime.token(), [&] { dismissed.set(); }});
          shown.presented = [&] { drawn.set(); };
          anchor.popups.push_back(std::move(shown));
        }
        return desktop::ui::column("root", {anchor, desktop::ui::label("status", status)});
      };
      desktop::ui::WindowHost::Options options;
      options.name = "popup owner";
      options.idle = [&] { idle.set(); };
      desktop::ui::WindowHost host(executor, view, fonts, pictures, appearance.colors, options);
      auto opened = co_await dialog.openDialog(host.window(), "Popup owner");
      opened = opened && co_await host.window().setSize(200, 80);
      opened = opened && co_await host.window().reconfigured();
      opened = opened && host.start();
      check(opened, "a window host's owner opens");
      if (opened) {
        co_await drawn;
        check(host.popup("menu") != nullptr, "a declared popup opens and draws");
        check(co_await host.window().setSize(240, 90), "the owner resizes under its popup");
        co_await dismissed;
        check(host.popup("menu") == nullptr, "a withdrawn popup is dismissed");
        host.invalidate();
        check(host.popup("menu") == nullptr, "a dismissed popup stays closed while declared");
        declared = false;
        host.invalidate();
        declared = true;
        host.invalidate();
        co_await drawn;
        check(host.popup("menu") != nullptr, "a popup reopens once a declaration leaves it out");
        declared = false;
        host.invalidate();
        check(host.popup("menu") == nullptr, "a popup closes when the declaration leaves it out");

        host.perform([&]() -> desktop::base::Async<bool> {
          co_await gate;
          status = "Done";
          done.set();
          co_return true;
        });
        gate.set();
        co_await done;
        const auto *shown = host.tree().find("status");
        check(shown && shown->element.label == "Done", "finished work rebuilds the declaration");
        host.perform([&]() -> desktop::base::Async<bool> {
          co_await gate;
          co_return true;
        });
      }
      host.stop();
      if (opened) {
        check(!host.idle(), "unfinished work keeps a stopped host busy");
        gate.set();
      }
      co_await idle;
      check(host.idle(), "a window host drains its popups before resource destruction");
      host.close();
    }
    executor.stop();
  }(executor, parent, popup, replacement, dialog, refused, failures));
  executor.run();
  for (auto *window : {&refused, &dialog, &replacement, &popup, &parent}) {
    window->stop();
  }
  executor.drain();
  for (auto *window : {&refused, &dialog, &replacement, &popup, &parent}) {
    window->close();
  }
  return failures;
}

// Workspaces: made, renamed, shown and deleted through the Compositor interface, with focus leaving
// a window whose workspace is hidden and coming back with it, and the refusals. Leaves the
// workspaces as it found them. See services/windows.md, Workspaces.
static int useWorkspaces() {
  debugf("Using workspaces:\n");
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::base::Channel channel;
  if (auto status = openService("windows", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"windows\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Compositor::kInterfaceId);
  desktop::rpc::Compositor::Client compositor(transport);
  transport.start();
  desktop::window::Window window(executor);
  desktop::window::Window other(executor);

  executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Compositor::Client &compositor,
                    desktop::window::Window &window, desktop::window::Window &other,
                    int &failures) -> desktop::base::Task {
    using desktop::SystemCallError;
    auto fail = [&failures](const char *what) {
      debugf("  %s\n", what);
      ++failures;
    };
    struct Listed {
      std::vector<std::pair<uint32_t, std::string>> workspaces;
      uint32_t shown = 0;
      uint32_t generation = 0;
    };
    auto list = [&compositor](uint32_t since) -> desktop::base::Async<std::optional<Listed>> {
      auto request = compositor.workspacesRequest();
      request.setSince(since);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        co_return std::nullopt;
      }
      Listed listed;
      for (auto workspace : answer.results().getWorkspaces()) {
        listed.workspaces.emplace_back(workspace.getIdentifier(), workspace.getName().cStr());
      }
      listed.shown = answer.results().getShown();
      listed.generation = answer.results().getGeneration();
      co_return listed;
    };
    auto show = [&compositor](uint32_t workspace) {
      auto request = compositor.showWorkspaceRequest();
      request.setWorkspace(workspace);
      return request.send();
    };
    auto rename = [&compositor](uint32_t workspace, const char *name) {
      auto request = compositor.renameWorkspaceRequest();
      request.setWorkspace(workspace);
      request.setName(name);
      return request.send();
    };
    auto erase = [&compositor](uint32_t workspace) {
      auto request = compositor.deleteWorkspaceRequest();
      request.setWorkspace(workspace);
      return request.send();
    };
    // Reads input until an event of `kind` arrives, giving up after a few batches without one.
    auto await = [](desktop::window::Window &window,
                    desktop::window::Input kind) -> desktop::base::Async<bool> {
      std::vector<desktop::window::Event> events;
      for (int batch = 0; batch < 8; ++batch) {
        events.clear();
        if (!co_await window.input(events)) {
          co_return false;
        }
        for (const auto &event : events) {
          if (event.kind == kind) {
            co_return true;
          }
        }
      }
      co_return false;
    };

    auto before = co_await list(0);
    if (!before || before->workspaces.empty()) {
      fail("the compositor listed no workspaces.");
      executor.stop();
      co_return;
    }
    auto home = before->shown;

    if (!co_await window.open("Workspace window") ||
        !co_await await(window, desktop::window::Input::kFocused)) {
      fail("the window did not open with focus.");
      executor.stop();
      co_return;
    }

    // A new workspace is shown, which takes focus from a window it does not hold.
    auto request = compositor.createWorkspaceRequest();
    request.setName("");
    auto created = co_await request.send();
    if (!created.ok()) {
      fail("making a workspace failed.");
      executor.stop();
      co_return;
    }
    auto made = created.results().getWorkspace();
    auto after = co_await list(before->generation);
    if (!after || after->shown != made ||
        after->workspaces.size() != before->workspaces.size() + 1 ||
        !after->workspaces.back().second.starts_with("Workspace ")) {
      fail("a new workspace was not listed last, with a default name, and shown.");
    }
    if (!co_await await(window, desktop::window::Input::kUnfocused)) {
      fail("a window in a workspace no longer shown kept focus.");
    }

    // A window opened now is in the new workspace; deleting it gives the window to the first,
    // where it waits behind the one focused there.
    if (!co_await other.open("Second workspace window")) {
      fail("the second window did not open.");
    }

    if (auto renamed = co_await rename(made, "Suite"); !renamed.ok()) {
      fail("renaming the workspace failed.");
    } else if (auto named = co_await list(0);
               !named || named->workspaces.back().second != "Suite") {
      fail("the workspace was not listed with its new name.");
    }
    if ((co_await rename(made, "")).status() != SystemCallError::kInvalid) {
      fail("an empty name was not refused with kInvalid.");
    }
    if ((co_await rename(0, "Nowhere")).status() != SystemCallError::kNotFound ||
        (co_await show(0)).status() != SystemCallError::kNotFound ||
        (co_await erase(0)).status() != SystemCallError::kNotFound) {
      fail("a workspace that does not exist was not refused with kNotFound.");
    }

    // Showing the first again gives focus back to the window it had.
    if (!(co_await show(home)).ok() || !co_await await(window, desktop::window::Input::kFocused)) {
      fail("showing the first workspace again did not focus its window.");
    }

    if (!(co_await erase(made)).ok()) {
      fail("deleting the workspace failed.");
    }
    auto last = co_await list(0);
    if (!last || last->workspaces != before->workspaces || last->shown != home) {
      fail("deleting the workspace did not leave the list as it was.");
    }
    if (last && last->workspaces.size() == 1 &&
        (co_await erase(home)).status() != SystemCallError::kInvalid) {
      fail("the only workspace was not refused with kInvalid.");
    }
    executor.stop();
  }(executor, compositor, window, other, failures));
  executor.run();

  other.stop();
  window.stop();
  transport.stop();
  executor.drain();
  other.close();
  window.close();
  transport.close();
  return failures;
}

// The workspaces are kept under /User, and a window is kept there as the program the Loader says
// opened it, which here is this one. The shown workspace is renamed to a name only this run uses,
// so the file read is one written now; its places are reset first, so the suite's own place is one
// this window made. Leaves the name as it found it. See services/windows.md, Keeping workspaces.
static int keepWorkspaces() {
  debugf("Keeping workspaces:\n");
  constexpr const char *kFile = "/User/State/Compositor/Workspaces.json";
  constexpr const char *kApplication = "TestSuite";
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::base::Channel channel;
  if (auto status = openService("windows", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"windows\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  auto fail = [&failures](const char *what) {
    debugf("  %s\n", what);
    ++failures;
  };
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Compositor::kInterfaceId);
  desktop::rpc::Compositor::Client compositor(transport);
  transport.start();
  desktop::window::Window window(executor);

  auto unique =
      "Kept " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  uint32_t shown = 0;
  std::string before;
  auto rename = [&compositor](uint32_t workspace, std::string name) -> desktop::base::Async<bool> {
    auto request = compositor.renameWorkspaceRequest();
    request.setWorkspace(workspace);
    request.setName(name.c_str());
    co_return (co_await request.send()).ok();
  };

  executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Compositor::Client &compositor,
                    desktop::window::Window &window, auto &rename, const std::string &unique,
                    uint32_t &shown, std::string &before, auto &fail) -> desktop::base::Task {
    auto listing = compositor.workspacesRequest();
    listing.setSince(0);
    auto listed = co_await listing.send();
    if (!listed.ok()) {
      fail("the workspaces could not be listed.");
      executor.stop();
      co_return;
    }
    shown = listed.results().getShown();
    for (auto workspace : listed.results().getWorkspaces()) {
      if (workspace.getIdentifier() == shown) {
        before = workspace.getName().cStr();
      }
    }

    auto reset = compositor.resetWorkspaceRequest();
    reset.setWorkspace(shown);
    if (!(co_await reset.send()).ok()) {
      fail("resetting the workspace shown failed.");
    }
    auto unknown = compositor.resetWorkspaceRequest();
    unknown.setWorkspace(0);
    if ((co_await unknown.send()).status() != desktop::SystemCallError::kNotFound) {
      fail("resetting a workspace that does not exist was not refused with kNotFound.");
    }
    if (!co_await rename(shown, unique)) {
      fail("renaming the workspace shown failed.");
    }
    if (!co_await window.open("Kept window")) {
      fail("the window did not open.");
    }
    executor.stop();
  }(executor, compositor, window, rename, unique, shown, before, fail));
  executor.run();
  window.stop();
  executor.drain();
  window.close();

  // Saved a second after the last change, so read until it is or a few seconds have gone.
  auto saved = false;
  for (int attempt = 0; attempt < 50 && !saved && !failures; ++attempt) {
    timespec pause = {0, 100'000'000};
    nanosleep(&pause, nullptr);
    auto descriptor = open(kFile, O_RDONLY);
    if (descriptor < 0) {
      continue;
    }
    std::string text;
    char buffer[4096];
    for (ssize_t count; (count = read(descriptor, buffer, sizeof(buffer))) > 0;) {
      text.append(buffer, static_cast<size_t>(count));
    }
    close(descriptor);

    desktop::settings::Value document;
    desktop::settings::Diagnostic error;
    if (!desktop::settings::parseJson(text, document, error)) {
      continue;
    }
    const auto *workspaces = document.find("workspaces");
    if (workspaces == nullptr || !workspaces->isArray()) {
      continue;
    }
    for (const auto &workspace : workspaces->asArray()) {
      const auto *name = workspace.find("name");
      const auto *remembered = workspace.find("remembered");
      saved = saved || (name && name->isString() && name->asString() == unique && remembered &&
                        remembered->find(kApplication));
    }
  }
  if (!failures && !saved) {
    fail("the workspace was not saved with a place for this program.");
  }

  executor.spawn([](desktop::base::Executor &executor, auto &rename, uint32_t shown,
                    const std::string &before, auto &fail) -> desktop::base::Task {
    if (!before.empty() && !co_await rename(shown, before)) {
      fail("the workspace's name could not be put back.");
    }
    executor.stop();
  }(executor, rename, shown, before, fail));
  executor.run();

  transport.stop();
  executor.drain();
  transport.close();
  return failures;
}

// A window can ask to open fullscreen, and where its application's last window was left outweighs
// the request. The suite cannot press Super+Enter, so fullscreen is told by size: the whole
// display, where a tiled window has a caption. A window can also ask to float, told by its taking
// the size it asks for at once, which a tiled one only keeps, and it leaves where the application
// goes back to as it was. The workspace shown is reset before and after, so neither an earlier run
// nor this one leaves a place for the suite. See services/windows.md, Where windows go back to.
static int openPresented() {
  debugf("Opening a window fullscreen or floating:\n");
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::base::Channel channel;
  if (auto status = openService("windows", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"windows\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  auto fail = [&failures](const char *what) {
    debugf("  %s\n", what);
    ++failures;
  };
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Compositor::kInterfaceId);
  desktop::rpc::Compositor::Client compositor(transport);
  transport.start();

  // Forgets where the suite's windows go back to in the workspace shown.
  auto reset = [&] {
    executor.spawn([](desktop::base::Executor &executor,
                      desktop::rpc::Compositor::Client &compositor,
                      auto &fail) -> desktop::base::Task {
      auto listing = compositor.workspacesRequest();
      listing.setSince(0);
      auto listed = co_await listing.send();
      auto request = compositor.resetWorkspaceRequest();
      request.setWorkspace(listed.ok() ? listed.results().getShown() : 0);
      if (!listed.ok() || !(co_await request.send()).ok()) {
        fail("the workspace shown could not be reset.");
      }
      executor.stop();
    }(executor, compositor, fail));
    executor.run();
  };

  // Opens a window, reads the size it was given, and closes it. The redraw answers after a pass
  // that reaped the window, so the next opens with this one remembered.
  using desktop::window::Presentation;
  auto openAndClose = [&](const char *title, Presentation presentation) {
    desktop::window::Window window(executor);
    desktop::window::Configuration configuration;
    executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &window,
                      const char *title, Presentation presentation,
                      desktop::window::Configuration &configuration,
                      auto &fail) -> desktop::base::Task {
      if (co_await window.open(title, desktop::window::Role::kTiled, presentation)) {
        configuration = window.configuration();
      } else {
        fail("a window did not open.");
      }
      executor.stop();
    }(executor, window, title, presentation, configuration, fail));
    executor.run();
    window.stop();
    executor.drain();
    window.close();

    executor.spawn([](desktop::base::Executor &executor,
                      desktop::rpc::Compositor::Client &compositor) -> desktop::base::Task {
      co_await compositor.redrawRequest().send();
      executor.stop();
    }(executor, compositor));
    executor.run();
    return configuration;
  };

  reset();

  // Only a tiled window has a place in the tree to come back to or float out of.
  executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Compositor::Client &compositor,
                    auto &fail) -> desktop::base::Task {
    for (auto presentation : {::Presentation::FULLSCREEN, ::Presentation::FLOATING}) {
      auto request = compositor.createWindowRequest();
      request.setTitle("Presented overlay");
      request.setRole(::WindowRole::OVERLAY);
      request.setPresentation(presentation);
      request.handles.payer =
          desktop::base::ProcessRef(desktop::kCurrentProcess)
              .duplicate(desktop::ProcessRights::kCharge | desktop::ProcessRights::kTransfer);
      if ((co_await request.send()).status() != desktop::SystemCallError::kInvalid) {
        fail("an overlay asking to be fullscreen or float was not refused with kInvalid.");
      }
    }
    executor.stop();
  }(executor, compositor, fail));
  executor.run();

  auto tiled = openAndClose("Tiled", Presentation::kNormal);
  auto overridden = openAndClose("Asks after closing tiled", Presentation::kFullscreen);
  if (overridden.width != tiled.width || overridden.height != tiled.height) {
    fail("a request for fullscreen outweighed the tiled place remembered.");
  }

  reset();
  auto requested = openAndClose("Asks with nothing remembered", Presentation::kFullscreen);
  if (requested.width < tiled.width || requested.height <= tiled.height) {
    fail("a request for fullscreen with nothing remembered was not given the display.");
  }
  auto returned = openAndClose("Returns fullscreen", Presentation::kNormal);
  if (returned.width != requested.width || returned.height != requested.height) {
    fail("a window did not go back fullscreen after one closed fullscreen.");
  }

  // A window that asked to float takes the size it asks for at once, and closing it leaves the
  // suite going back to its tiled place.
  reset();
  tiled = openAndClose("Tiled", Presentation::kNormal);
  {
    desktop::window::Window window(executor);
    executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &window,
                      auto &fail) -> desktop::base::Task {
      if (!co_await window.open("Floats", desktop::window::Role::kTiled, Presentation::kFloating)) {
        fail("a window asking to float did not open.");
      } else if (!co_await window.setSize(400, 300) || !co_await window.reconfigured() ||
                 window.configuration().width != 400 || window.configuration().height != 300) {
        fail("a window asking to float did not take the size it asked for.");
      }
      executor.stop();
    }(executor, window, fail));
    executor.run();
    window.stop();
    executor.drain();
    window.close();
  }
  auto back = openAndClose("Returns tiled", Presentation::kNormal);
  if (back.width != tiled.width || back.height != tiled.height) {
    fail("a window that floated as it asked changed where its application goes back to.");
  }

  reset();
  transport.stop();
  executor.drain();
  transport.close();
  return failures;
}

// A tab hidden behind another has its commits answered at most about once a second, so an
// animation no one can see costs little, while the tab shown is answered as before. See
// services/windows.md.
static int hideTabs() {
  debugf("Throttling a hidden tab:\n");
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  using Clock = std::chrono::steady_clock;
  int failures = 0;

  // Commits `count` frames, each changing a small square, and adds up how long they took to be
  // answered. A window that is not open, or a commit that fails, fails the test.
  auto draw = [](desktop::base::Executor &executor, desktop::window::Window &window, int count,
                 uint64_t &microseconds, int &failures) -> desktop::base::Task {
    for (int index = 0; index < count; ++index) {
      auto frame = co_await window.acquire();
      if (!frame.valid()) {
        debugf("  no frame to draw in.\n");
        ++failures;
        break;
      }
      const auto surface = frame.surface();
      for (uint32_t y = 0; y < surface.height; ++y) {
        std::fill_n(surface.rowAt(y), surface.width, (index % 2) ? 0x00304060u : 0x00406030u);
      }

      desktop::window::Rectangle damage{0, 0, std::min(surface.width, 8u),
                                        std::min(surface.height, 8u)};
      auto started = Clock::now();
      auto result = co_await window.commit(std::move(frame), &damage, 1);
      microseconds += static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count());
      if (result == desktop::window::CommitResult::kFailed) {
        debugf("  a commit failed.\n");
        ++failures;
        break;
      }
    }
    executor.stop();
  };

  auto open = [](desktop::base::Executor &executor, desktop::window::Window &window,
                 const char *title, bool &opened) -> desktop::base::Task {
    opened = co_await window.open(title);
    executor.stop();
  };

  // The second window opens as a tab of the first, which was focused when it opened, and hides
  // it.
  desktop::window::Window behind(executor);
  desktop::window::Window front(executor);
  auto opened = false;
  uint64_t unused = 0;
  executor.spawn(open(executor, behind, "Hidden tab", opened));
  executor.run();
  if (opened) {
    executor.spawn(draw(executor, behind, 1, unused, failures));
    executor.run();
    opened = false;
    executor.spawn(open(executor, front, "Shown tab", opened));
    executor.run();
  }
  if (!opened) {
    debugf("  the window library could not open the two windows.\n");
    ++failures;
  } else {
    executor.spawn(draw(executor, front, 1, unused, failures));
    executor.run();

    // The first commit after hiding is answered at once; the two after it a second apart.
    uint64_t hidden = 0;
    executor.spawn(draw(executor, behind, 3, hidden, failures));
    executor.run();
    uint64_t shown = 0;
    executor.spawn(draw(executor, front, 3, shown, failures));
    executor.run();

    desktop::base::logInfo("  three commits hidden took %llu us, and shown %llu us",
                           static_cast<unsigned long long>(hidden),
                           static_cast<unsigned long long>(shown));
    if (hidden < 1'500'000) {
      debugf("  three commits to a hidden tab took %llu us, not two seconds.\n",
             static_cast<unsigned long long>(hidden));
      ++failures;
    }
    if (shown >= 1'500'000) {
      debugf("  three commits to the tab shown took %llu us, as though it were throttled.\n",
             static_cast<unsigned long long>(shown));
      ++failures;
    }
  }

  front.stop();
  behind.stop();
  executor.drain();
  front.close();
  behind.close();
  return failures;
}

// Measures composition, presentation and call response times for the workloads described in
// services/windows.md, Measuring composition. Includes retained-window movement so the figures
// cover shadows as well as tiled client damage.
//
// Whatever else draws meanwhile, such as the cursor or another window, is in the figures too.
static int measureComposition() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::base::Channel channel;
  if (auto status = openService("windows", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"windows\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Compositor::kInterfaceId);
  desktop::rpc::Compositor::Client compositor(transport);
  transport.start();

  int failures = 0;
  std::vector<RecordedPass> passes;
  auto latest = [&]() -> std::optional<uint64_t> {
    bool read = false;
    executor.spawn(readPasses(executor, compositor, 0, passes, read));
    executor.run();
    if (!read) {
      return std::nullopt;
    }
    return passes.empty() ? 0 : passes.back().sequence;
  };

  // Logs the passes after `since`, and how long each of `answers`, which are `what`, took to be
  // answered.
  constexpr int kFrames = 60;
  auto report = [&](const char *name, uint64_t since, std::vector<uint64_t> *answers,
                    const char *what) {
    bool read = false;
    executor.spawn(readPasses(executor, compositor, since, passes, read));
    executor.run();
    if (!read) {
      debugf("  the compositor did not report its passes.\n");
      ++failures;
      return;
    }
    std::vector<uint64_t> composite, present, rectangles, pixels, gpu;
    for (const auto &pass : passes) {
      composite.push_back(pass.composite);
      present.push_back(pass.present);
      rectangles.push_back(pass.rectangles);
      pixels.push_back(pass.pixels);
      if (pass.gpu) {
        gpu.push_back(pass.gpu);
      }
    }
    desktop::base::logInfo("Composition, %s, %zu passes, min / median / max:", name, passes.size());
    desktop::base::logInfo("  drawing: %s us; presenting: %s us; rectangles: %s; pixels: %s",
                           spread(composite).c_str(), spread(present).c_str(),
                           spread(rectangles).c_str(), spread(pixels).c_str());
    if (!gpu.empty()) {
      desktop::base::logInfo("  on the GPU, of %zu timed: %s us", gpu.size(), spread(gpu).c_str());
    }
    if (answers) {
      desktop::base::logInfo("  %zu %s answered after: %s us", answers->size(), what,
                             spread(*answers).c_str());
    }
  };

  desktop::window::Window window(executor);
  auto opened = false;
  executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &window,
                    bool &opened) -> desktop::base::Task {
    opened = co_await window.open("Composition timing");
    executor.stop();
  }(executor, window, opened));
  executor.run();
  if (!opened) {
    debugf("  the window library could not open a window.\n");
    transport.close();
    return 1;
  }

  enum class Change { kWhole, kLine, kSquare };
  const struct {
    const char *name;
    Change change;
  } workloads[] = {
      {"the whole window", Change::kWhole},
      {"a line of text", Change::kLine},
      {"a small square", Change::kSquare},
  };

  for (const auto &workload : workloads) {
    auto since = latest();
    if (!since) {
      debugf("  the compositor did not report its passes.\n");
      ++failures;
      break;
    }

    std::vector<uint64_t> commits;
    uint32_t width = 0;
    uint32_t height = 0;
    auto shown = true;
    executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &window,
                      Change change, std::vector<uint64_t> &commits, uint32_t &width,
                      uint32_t &height, bool &shown) -> desktop::base::Task {
      using Clock = std::chrono::steady_clock;
      for (int index = 0; index < kFrames; ++index) {
        auto frame = co_await window.acquire();
        if (!frame.valid()) {
          shown = false;
          break;
        }
        const auto surface = frame.surface();
        width = surface.width;
        height = surface.height;
        auto color = (index % 2) ? 0x00304060u : 0x00406030u;
        for (uint32_t y = 0; y < surface.height; ++y) {
          std::fill_n(surface.rowAt(y), surface.width, color);
        }

        // A text line at 20 logical units, and a square of 32 pixels, each moving down the window.
        auto scale = frame.configuration().scale;
        auto line = std::min(surface.height, desktop::window::pixelsFor(20, scale));
        auto side = std::min({surface.width, surface.height, 32u});
        desktop::window::Rectangle damage{0, 0, surface.width, surface.height};
        if (change == Change::kLine) {
          damage = {0, (index * line) % (surface.height - line + 1), surface.width, line};
        } else if (change == Change::kSquare) {
          damage = {(index * side) % (surface.width - side + 1),
                    (index * side) % (surface.height - side + 1), side, side};
        }

        auto started = Clock::now();
        auto result = co_await window.commit(std::move(frame), &damage, 1);
        commits.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count()));
        if (result != desktop::window::CommitResult::kPresented) {
          // A reconfiguration redraws the next frame in full, which the library asks for anyway.
          shown &= result == desktop::window::CommitResult::kReconfigured;
        }
      }
      executor.stop();
    }(executor, window, workload.change, commits, width, height, shown));
    executor.run();
    if (!shown) {
      debugf("  the window library could not show %s.\n", workload.name);
      ++failures;
      continue;
    }

    char name[96];
    snprintf(name, sizeof(name), "%s of a %ux%u window", workload.name, width, height);
    report(name, *since, &commits, "commits");
  }

  // The whole screen, as a scale or layout change redraws it: the desktop, every frame and caption,
  // and every window.
  if (auto since = latest()) {
    std::vector<uint64_t> answers;
    auto redrawn = true;
    executor.spawn([](desktop::base::Executor &executor,
                      desktop::rpc::Compositor::Client &compositor, std::vector<uint64_t> &answers,
                      bool &redrawn) -> desktop::base::Task {
      using Clock = std::chrono::steady_clock;
      for (int index = 0; index < kFrames; ++index) {
        auto started = Clock::now();
        auto answer = co_await compositor.redrawRequest().send();
        if (!answer.ok()) {
          debugf("  redrawing the screen failed with %ld.\n", static_cast<long>(answer.status()));
          redrawn = false;
          break;
        }
        answers.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count()));
      }
      executor.stop();
    }(executor, compositor, answers, redrawn));
    executor.run();
    if (redrawn) {
      report("the whole screen", *since, &answers, "redraws");
    } else {
      ++failures;
    }
  } else {
    debugf("  the compositor did not report its passes.\n");
    ++failures;
  }

  // ui-demo animating in a tab in front of this window: everything the compositor drew while it
  // ran, including opening and closing its window and the layout changes they caused. Meanwhile,
  // how long the compositor takes to answer a call that asks it for nothing, which is how late it
  // handles input or a commit while something animates.
  if (auto since = latest()) {
    const char *arguments[] = {"ui-demo", "--frames=120"};
    desktop::base::SpawnRequest request;
    request.name = "ui-demo";
    request.arguments = arguments;
    request.argumentCount = 2;
    uint64_t id = 0, ended = 0;
    int status = -1;
    std::vector<uint64_t> answers;
    auto started = !desktop::base::spawn(request, &id);
    while (started && !desktop::base::waitFor(id, false, &ended, &status) && !ended) {
      executor.spawn([](desktop::base::Executor &executor,
                        desktop::rpc::Compositor::Client &compositor,
                        std::vector<uint64_t> &answers) -> desktop::base::Task {
        using Clock = std::chrono::steady_clock;
        auto asked = Clock::now();
        auto request = compositor.passesRequest();
        request.setSince(UINT64_MAX);
        auto answer = co_await request.send();
        if (answer.ok()) {
          answers.push_back(static_cast<uint64_t>(
              std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - asked).count()));
        }
        executor.stop();
      }(executor, compositor, answers));
      executor.run();
    }
    if (!started || ended != id || status != 0) {
      debugf("  ui-demo did not run to completion.\n");
      ++failures;
    } else {
      report("ui-demo animating 120 frames", *since, nullptr, nullptr);
      desktop::base::logInfo("  %zu calls meanwhile answered after: %s us", answers.size(),
                             spread(answers).c_str());
    }
  } else {
    debugf("  the compositor did not report its passes.\n");
    ++failures;
  }

  // Move retained content, as a drag does, without allocating or redrawing client buffers. This
  // exercises shadow rendering, which tiled commits and redraws of a tiled desktop do not.
  desktop::window::Window overlay(executor);
  desktop::window::Rectangle granted;
  auto ready = false;
  executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &overlay,
                    desktop::window::Rectangle &granted, bool &ready) -> desktop::base::Task {
    if (co_await overlay.open("Moving overlay timing", desktop::window::Role::kOverlay)) {
      if ((co_await overlay.setGeometry(40, 40, 400, 300, &granted)) &&
          (co_await overlay.reconfigured())) {
        auto frame = co_await overlay.acquire();
        if (frame.valid()) {
          auto surface = frame.surface();
          for (uint32_t y = 0; y < surface.height; ++y) {
            std::fill_n(surface.rowAt(y), surface.width, 0x00406030u);
          }
          ready = (co_await overlay.commit(std::move(frame), nullptr, 0)) ==
                  desktop::window::CommitResult::kPresented;
        }
      }
    }
    // Let the 140 ms entrance finish before measuring movement alone.
    auto timer = desktop::base::Timer::create();
    timer.setAfter(std::chrono::microseconds(200'000));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    executor.stop();
  }(executor, overlay, granted, ready));
  executor.run();
  if (auto since = latest(); ready && since) {
    std::vector<uint64_t> moves;
    auto moved = true;
    executor.spawn([](desktop::base::Executor &executor, desktop::window::Window &overlay,
                      const desktop::window::Rectangle &granted, std::vector<uint64_t> &moves,
                      bool &moved) -> desktop::base::Task {
      using Clock = std::chrono::steady_clock;
      auto timer = desktop::base::Timer::create();
      for (int index = 0; index < kFrames; ++index) {
        auto offset = index < kFrames / 2 ? index : kFrames - index;
        auto started = Clock::now();
        if (!co_await overlay.setGeometry(static_cast<int32_t>(granted.x) + offset * 2,
                                          static_cast<int32_t>(granted.y) + offset, granted.width,
                                          granted.height)) {
          moved = false;
          break;
        }
        moves.push_back(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count()));
        // Geometry replies do not wait for presentation. Leave damage to the compositor's pacing
        // rather than force a full-screen redraw to synchronize each movement.
        timer.setAfter(std::chrono::microseconds(16'667));
        (void)co_await desktop::base::Awaitable(executor, timer.handle());
      }
      timer.setAfter(std::chrono::microseconds(100'000));
      (void)co_await desktop::base::Awaitable(executor, timer.handle());
      executor.stop();
    }(executor, overlay, granted, moves, moved));
    executor.run();
    if (moved) {
      report("a moving overlay with retained content", *since, &moves, "geometry calls");
      if (passes.empty()) {
        debugf("  moving a shown overlay scheduled no composition passes.\n");
        ++failures;
      }
    } else {
      debugf("  the window library could not move the overlay.\n");
      ++failures;
    }
  } else {
    debugf("  the moving overlay could not be prepared or its passes read.\n");
    ++failures;
  }
  overlay.stop();
  executor.drain();
  overlay.close();

  window.stop();
  executor.drain();
  window.close();
  transport.close();
  return failures;
}

// The pointer device class. The compositor turns its events into a cursor (see
// services/windows.md); this checks the device.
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

  // The kind of device is decided by which driver bound it. Every device set except the PC's
  // hardware set asks for a tablet, which reports absolute positions; the PC's hardware set has a
  // PS/2 mouse. A device reporting the other kind was matched to the wrong driver.
  if (absolute == relative) {
    debugf("  pointer/0 reports %s motion, and the build asks for the other.\n",
           absolute ? "absolute" : "relative");
    ++failures;
  }

  // An absolute device with no range cannot be scaled onto a screen, so the driver should not have
  // published it; a relative device has no range.
  if (absolute ? (!width || !height) : (width || height)) {
    debugf("  a %s pointer whose axes are %ux%u.\n", absolute ? "absolute" : "relative", width,
           height);
    ++failures;
  }

  // Nothing is read: no one types in a headless run, so a read would never return. Event handling
  // is checked with the cursor, not here.
  debugf("  pointer/0 is %s in %ux%u.\n", absolute ? "absolute" : "relative", width, height);
  executor.stop();
}

// Parses USB HID report descriptors, using drivers/usbhid's parser compiled in here. The two QEMU
// devices exercise only two descriptors, so report ids, sixteen-bit fields and negative ranges are
// checked against descriptors written out by hand.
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

  desktop::hid::ReportMap keyboard;
  if (!keyboard.parse(kKeyboard, sizeof(kKeyboard))) {
    debugf("  a boot keyboard descriptor would not parse.\n");
    return 1;
  }

  // The LED items are output items, which belong to a separate output report; counting them here
  // would shift every key slot by eight bits.
  if (keyboard.identified() || (keyboard.length(0) != 8)) {
    debugf("  a boot keyboard report is %llu byte(s), with%s ids.\n",
           static_cast<unsigned long long>(keyboard.length(0)), keyboard.identified() ? "" : "out");
    ++failures;
  }

  const desktop::hid::Field *shift = nullptr;
  const desktop::hid::Field *keys = nullptr;
  for (const auto &field : keyboard.fields()) {
    if (field.usagePage != desktop::hid::kPageKeyboard) {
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

  // Left shift held with A down, as sent for a capital A.
  static const unsigned char kTyped[] = {0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
  if (!desktop::hid::fieldValue(*shift, kTyped, sizeof(kTyped)) ||
      (desktop::hid::fieldValue(*keys, kTyped, sizeof(kTyped), 0) != 4) ||
      desktop::hid::fieldValue(*keys, kTyped, sizeof(kTyped), 1)) {
    debugf("  shift and A read back as %ld and %ld.\n",
           static_cast<long>(desktop::hid::fieldValue(*shift, kTyped, sizeof(kTyped))),
           static_cast<long>(desktop::hid::fieldValue(*keys, kTyped, sizeof(kTyped), 0)));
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

  desktop::hid::ReportMap tablet;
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

  const desktop::hid::Field *x = nullptr;
  const desktop::hid::Field *wheel = nullptr;
  const desktop::hid::Field *left = nullptr;
  for (const auto &field : tablet.fields()) {
    if ((field.usagePage == desktop::hid::kPageGenericDesktop) &&
        (field.usage == desktop::hid::kUsageX)) {
      x = &field;
    } else if ((field.usagePage == desktop::hid::kPageGenericDesktop) &&
               (field.usage == desktop::hid::kUsageWheel)) {
      wheel = &field;
    } else if ((field.usagePage == desktop::hid::kPageButton) && (field.usage == 1)) {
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

  // A report body: the left button down, the pen two thirds across and at the far edge, and the
  // wheel two detents towards the user, which exercises a signed field.
  static const unsigned char kMoved[] = {0x01, 0x00, 0x40, 0xff, 0x7f, 0xfe};
  auto place = desktop::hid::fieldValue(*x, kMoved, sizeof(kMoved));
  auto turned = desktop::hid::fieldValue(*wheel, kMoved, sizeof(kMoved));
  if ((place != 16384) || (turned != -2) ||
      !desktop::hid::fieldValue(*left, kMoved, sizeof(kMoved))) {
    debugf("  the tablet reads back at %ld with the wheel at %ld.\n", static_cast<long>(place),
           static_cast<long>(turned));
    ++failures;
  }

  // A field past the end of a short report reads as nothing rather than as the bytes that follow.
  if (desktop::hid::fieldValue(*wheel, kMoved, 4)) {
    debugf("  a field past the end of a report read as something.\n");
    ++failures;
  }

  // An item whose data runs past the end of the descriptor, a malformed case a device could send.
  static const unsigned char kTruncated[] = {0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x26, 0xff};
  desktop::hid::ReportMap truncated;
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

  desktop::base::Channel channel;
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
  desktop::base::Channel device;

  {
    desktop::base::rpc::Client transport(executor, std::move(channel),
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

  if (!device.valid()) {
    debugf("  nothing answers to pointer/0, and the build gives both machines one.\n");
    return 1;
  }

  desktop::base::rpc::Client transport(executor, std::move(device),
                                       desktop::rpc::Pointer::kInterfaceId);
  desktop::rpc::Pointer::Client pointer(transport);
  transport.start();
  executor.spawn(pointerCaller(executor, pointer, failures, relative));
  executor.run();

  transport.close();
  return failures;
}

static int useDisplay() {
  debugf("Drawing on the display:\n");

  desktop::base::Channel channel;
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
  desktop::base::Channel device;

  {
    desktop::base::rpc::Client transport(executor, std::move(channel),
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
        // The AMD driver shows the surface firmware left, in firmware's mode.
        firmware = (std::string_view(name.cStr()) == "driver.firmware-framebuffer") ||
                   (std::string_view(name.cStr()) == "driver.amdgpu");
        desktop::base::logInfo("Display test driver: %s", name.cStr());
      }
      executor.stop();
    }(executor, devices, firmware, failures));
    executor.run();
    executor.spawn(openDevice(executor, devices, "display/0", device, failures));
    executor.run();
    transport.stop();
  }

  if (!device.valid()) {
    debugf("  nothing answers to display/0, and the build gives both machines one.\n");
    return 1;
  }

  desktop::base::rpc::Client transport(executor, std::move(device),
                                       desktop::rpc::Display::kInterfaceId);
  desktop::rpc::Display::Client display(transport);
  transport.start();
  executor.spawn(displayCaller(executor, display, failures, firmware));
  executor.run();

  transport.close();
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

  // The build gives both machines three disks with one partition each, so finding none means a
  // table was not read or was misread.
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

  desktop::base::rpc::Client transport(executor, opened.handles.volume.take(),
                                       desktop::rpc::Block::kInterfaceId);
  desktop::rpc::Block::Client volume(transport);
  transport.start();

  auto described = co_await volume.infoRequest().send();
  if (!described.ok()) {
    debugf("  asking %s about itself failed with %ld.\n", names[0].cStr(),
           static_cast<long>(described.status()));
    ++failures;
    transport.close();
    executor.stop();
    co_return;
  }

  auto blocks = described.results().getBlockCount();
  printf("  %s: %llu blocks of %u bytes.\n", names[0].cStr(),
         static_cast<unsigned long long>(blocks), described.results().getBlockSize());

  constexpr size_t kBufferSize = 0x1000;
  LentBuffer buffer;
  if (!co_await borrowBuffer(volume, kBufferSize, buffer)) {
    ++failures;
    transport.close();
    executor.stop();
    co_return;
  }
  const unsigned char *mapped = buffer.bytes;

  // Block zero of a volume is the volume's first block, not the disk's. It holds whichever format
  // the build put on the volume: the FAT boot sector mtools wrote for tools/mkfatimage.py, or the
  // desktopfs superblock from tools/mkdesktopfs.py.
  //
  // Either is accepted because which volume becomes volume/0 depends on the order this machine's
  // transports report devices in, which differs between machines (fileSystemCaller finds the system
  // volume by identity for the same reason). The master boot record that would be there instead has
  // neither a plausible sector size nor the desktopfs magic.
  auto request = volume.readRequest();
  request.setBlock(0);
  request.setCount(1);
  request.setBuffer(buffer.id);
  request.setOffset(0);

  auto answer = co_await request.send();
  if (!answer.ok() || (answer.results().getTransferred() != 1)) {
    debugf("  reading the volume's first block failed with %ld.\n",
           static_cast<long>(answer.status()));
    ++failures;
  } else {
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

  // The bound. A volume holder reaches the disk through it, so a block past the end of the
  // partition must be refused here rather than passed to a disk that would read it.
  auto refused = volume.readRequest();
  refused.setBlock(blocks);
  refused.setCount(1);
  refused.setBuffer(buffer.id);
  refused.setOffset(0);

  auto declined = co_await refused.send();
  debugf("  reading one block past the end of %s said %ld.\n", names[0].cStr(),
         static_cast<long>(declined.status()));
  if (declined.ok()) {
    debugf("  a volume must not answer for a block outside itself.\n");
    ++failures;
  }

  // The lent buffers. A transfer names one by id and must stay inside it, the lent handle cannot
  // take the pages back from the driver, and a connection's limits hold.
  auto refusedWith = [&](desktop::SystemCallError said, desktop::SystemCallError wanted,
                         const char *what) {
    if (said != wanted) {
      debugf("  %s said %ld, wanted %ld.\n", what, static_cast<long>(said),
             static_cast<long>(wanted));
      ++failures;
    }
  };

  auto unknown = volume.readRequest();
  unknown.setCount(1);
  unknown.setBuffer(buffer.id + 1000);
  refusedWith((co_await unknown.send()).status(), desktop::SystemCallError::kNotFound,
              "reading into a buffer never lent");

  auto past = volume.readRequest();
  past.setCount(1);
  past.setBuffer(buffer.id);
  past.setOffset(kBufferSize - 256);
  refusedWith((co_await past.send()).status(), desktop::SystemCallError::kOutOfBounds,
              "reading past the end of a lent buffer");

  if (desktop::base::pagesetRevoke(buffer.pages.handle()) !=
      desktop::SystemCallError::kAccessDenied) {
    debugf("  a lent buffer's handle could revoke the driver's pages.\n");
    ++failures;
  }

  auto empty = volume.allocateRequest();
  empty.setSize(0);
  refusedWith((co_await empty.send()).status(), desktop::SystemCallError::kInvalid,
              "lending zero bytes");

  auto huge = volume.allocateRequest();
  huge.setSize(uint64_t{2} << 20);
  refusedWith((co_await huge.send()).status(), desktop::SystemCallError::kOutOfBounds,
              "lending more than a buffer may hold");

  auto forgotten = volume.releaseRequest();
  forgotten.setBuffer(buffer.id + 1000);
  refusedWith((co_await forgotten.send()).status(), desktop::SystemCallError::kNotFound,
              "releasing a buffer never lent");

  // As many more as the connection may hold, then one past that. Released again after, which also
  // checks that each one released is forgotten.
  std::vector<uint32_t> borrowed;
  for (;;) {
    auto more = volume.allocateRequest();
    more.setSize(kBufferSize);
    auto lent = co_await more.send();
    if (!lent.ok()) {
      if (lent.status() != desktop::SystemCallError::kOutOfBounds) {
        debugf("  lending past a connection's limit said %ld.\n", static_cast<long>(lent.status()));
        ++failures;
      }
      break;
    }
    borrowed.push_back(lent.results().getBuffer());
    if (borrowed.size() > 64) {
      debugf("  a connection was lent more than 64 buffers.\n");
      ++failures;
      break;
    }
  }
  for (auto id : borrowed) {
    auto release = volume.releaseRequest();
    release.setBuffer(id);
    auto released = co_await release.send();
    auto again = volume.releaseRequest();
    again.setBuffer(id);
    auto twice = co_await again.send();
    if (!released.ok() || (twice.status() != desktop::SystemCallError::kNotFound)) {
      debugf("  releasing buffer %u said %ld, and again %ld.\n", id,
             static_cast<long>(released.status()), static_cast<long>(twice.status()));
      ++failures;
    }
  }

  // Ids are one connection's: another channel to the same volume cannot name this one's buffer.
  auto otherRequest = volumes.openRequest();
  otherRequest.setName(names[0]);
  auto other = co_await otherRequest.send();
  if (!other.ok()) {
    debugf("  opening %s a second time failed with %ld.\n", names[0].cStr(),
           static_cast<long>(other.status()));
    ++failures;
  } else {
    desktop::base::rpc::Client otherTransport(executor, other.handles.volume.take(),
                                              desktop::rpc::Block::kInterfaceId);
    desktop::rpc::Block::Client otherVolume(otherTransport);
    otherTransport.start();

    auto borrowedElsewhere = otherVolume.readRequest();
    borrowedElsewhere.setCount(1);
    borrowedElsewhere.setBuffer(buffer.id);
    refusedWith((co_await borrowedElsewhere.send()).status(), desktop::SystemCallError::kNotFound,
                "reading into another channel's buffer");
    otherTransport.close();
  }

  // Several reads at once, as a file system doing demand paging issues them.
  //
  // This is not a speed check. It checks that a request arriving while others are outstanding is
  // queued rather than refused with kNotReady, which a page fault cannot act on. Ten is more than
  // the driver has slots for, so the last ones wait for a slot.
  constexpr uint32_t kAtOnce = 10;
  constexpr size_t kOverlapPage = 0x1000;
  constexpr size_t kOverlapSize = kAtOnce * kOverlapPage;

  LentBuffer overlapping;
  if (!co_await borrowBuffer(volume, kOverlapSize, overlapping)) {
    ++failures;
    transport.close();
    executor.stop();
    co_return;
  }
  const unsigned char *landed = overlapping.bytes;

  std::vector<desktop::rpc::Block::ReadSend> sent;
  sent.reserve(kAtOnce);

  for (uint32_t index = 0; index < kAtOnce; ++index) {
    auto concurrent = volume.readRequest();
    concurrent.setBlock(0);
    concurrent.setCount(1);
    concurrent.setBuffer(overlapping.id);
    concurrent.setOffset(uint64_t{index} * kOverlapPage);

    // Sent here and awaited below, so every read is outstanding by the end of this loop.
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

    // Every read was of the first block. Comparing against the copy read above checks the reads
    // against each other rather than the volume against a format.
    const auto *at = landed + uint64_t{index} * kOverlapPage;
    if (memcmp(at, mapped, 512) != 0) {
      debugf("  overlapping read %u landed something other than the first block.\n", index);
      ++failures;
      continue;
    }

    ++answered;
  }

  debugf("  %u of %u overlapping reads of one volume were answered.\n", answered, kAtOnce);

  transport.close();
  executor.stop();
  co_return;
}

// The statistics service, checked against the system calls it relays.
//
// The service is meant to relay the kernel's answers, not compute its own, so its answers must
// match the kernel's.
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

  // The free and cached counts change between readings, so they are compared loosely. The total and
  // the page size are fixed, so those are exact.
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
  size_t processorCount = desktop::kMaxProcessorInfoCount;
  desktop::base::systemProcessorInfo(directProcessors, &processorCount, &upMicroseconds);

  auto listedProcessors = processors.results().getProcessors();
  failures += listedProcessors.size() != processorCount;
  failures += !processors.results().getUpMicroseconds();

  for (auto processor : listedProcessors) {
    // Idle time includes the quantum in flight, so it can exceed the raw counter, but never the
    // uptime it is measured against.
    failures += processor.getIdleMicroseconds() > processors.results().getUpMicroseconds();
  }

  // Every process, in batches, as a caller would read them.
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

  // The kernel and the services this suite runs alongside are present, and the walk is in ascending
  // order with no repeats.
  failures += !sawKernel;
  failures += named != 3;
  failures += identities.size() < 4;
  for (size_t index = 1; index < identities.size(); ++index) {
    failures += identities[index] <= identities[index - 1];
  }

  // No process can have had more processor time than the machine's processors could provide.
  auto ceiling = processors.results().getUpMicroseconds() * listedProcessors.size();
  for (auto time : times) {
    failures += time > ceiling;
  }

  // The identities match the system call's. Compared as sets rather than for equality, since a
  // process can start or end between the two walks.
  uint64_t after = 0;
  auto matched = 0;
  for (;;) {
    desktop::ProcessListEntry entries[desktop::kMaxProcessListBatch];
    size_t got = desktop::kMaxProcessListBatch;
    if (desktop::base::processList(after, entries, &got) != desktop::SystemCallError::kSuccess) {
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

  // Most of them, not all, since the two walks are a moment apart.
  failures += matched < static_cast<int>(identities.size() - 2);

  // The mount table.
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

    // Every target is an absolute path, and every mount has a source and a format.
    failures += target.empty() || (target.front() != '/');
    failures += !mount.getSource().size();
    failures += !mount.getFormat().size();
    failures += !mount.getService().size();

    // The device is stat()'s st_dev, so it cannot be zero (zero means "still on the current mount"
    // in a Directory reply), and no two mounts may share one.
    failures += !mount.getDevice();
    failures += std::find(devices.begin(), devices.end(), mount.getDevice()) != devices.end();
    devices.push_back(mount.getDevice());

    if (target == "/Desktop") {
      sawSystem = true;

      // The running system install, mounted read-only. See Point::readOnly in the namespace.
      failures += !mount.getReadOnly();
      failures += std::string(mount.getFormat().cStr()) != "desktopfs";
    }
  }

  failures += !sawSystem;

  // A link is not a mount. /User and /Home name places on a volume already mounted under /Volumes,
  // so they must not appear here, and neither may /Volumes, which the namespace serves itself.
  for (auto mount : listedMounts) {
    std::string target = mount.getTarget().cStr();
    failures += (target == "/User") || (target == "/Home") || (target == "/Volumes");
  }

  // The threads of this process. Any other process could end between the listing and the question,
  // which is a valid answer rather than a failure.
  uint64_t ownId = 0;
  uint64_t ownParent = 0;
  processIds(ownId, ownParent);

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

  // None of them is running. A process asking about its own threads over RPC cannot have a thread
  // on a processor, since the server is using the processor to answer.
  //
  // They are not necessarily blocked either. Writing the request makes the server runnable, and the
  // server can be scheduled before the asking thread reaches its wait, so the asking thread may be
  // ready rather than blocked.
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

  // Every one is either ready or blocked, not starting or exiting.
  failures += settled != static_cast<int>(listedThreads.size());

  // Thread and process identities come from the same counter, so no thread shares its process's.
  for (auto thread : listedThreads) {
    failures += thread.getId() == ownId;
  }

  // An identity no process has is kNotFound rather than an empty list, so a caller can tell a
  // process with no threads from one that has ended.
  auto missingRequest = stats.threadsRequest();
  missingRequest.setProcess(999999);
  auto missing = co_await missingRequest.send();
  failures += missing.ok() || (missing.status() != desktop::SystemCallError::kNotFound);

  // Free space on /Desktop, which every machine has. desktopfs answers exactly, as a popcount of
  // its free map.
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

  // The system volume is sealed and nearly full, but how full depends on the image, so only the
  // numbers' consistency is checked.
  failures += !reportedSpace.getFiles();

  // A target with nothing mounted is kNotFound, as is a path inside a mount: answering for the
  // nearest mount above a path would mean guessing between nested mounts.
  auto nowhereRequest = stats.spaceRequest();
  nowhereRequest.setTarget("/nowhere");
  auto nowhere = co_await nowhereRequest.send();
  failures += nowhere.ok();

  // The devices and the allocator, which the service relays from two other sources.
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
    // Every bound device has a name, a class and a driver. Other fields may be absent: a device a
    // bus published rather than firmware described has no register window.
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

  // The same invariant the system call test checks, through the service: the totals must still add
  // up.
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

  desktop::base::Channel channel;
  if (auto status = openService("stats", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"stats\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Stats::kInterfaceId);
  desktop::rpc::Stats::Client stats(transport);

  transport.start();
  executor.spawn(statsCaller(executor, stats, failures));
  executor.run();

  transport.close();
  return failures;
}

static int useVolumes() {
  debugf("Asking what the partition layer found:\n");

  desktop::base::Channel channel;
  if (auto status = openService("volumes", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"volumes\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::VolumeRegistry::kInterfaceId);
  desktop::rpc::VolumeRegistry::Client volumes(transport);

  transport.start();
  executor.spawn(volumeRegistryCaller(executor, volumes, failures));
  executor.run();

  transport.close();
  return failures;
}

// The byte tools/mkfatimage.py wrote at an offset of /Desktop/Test/Sectors.txt: the self-describing
// sector tools/mkdisk.py builds for every --fixture file.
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

// A mapped file.
//
// File.map returns the pageset the file system caches the file's pages in, not a copy, so touching
// this memory fetches from the disk.
struct MappedFile {
  desktop::base::Pageset pages;
  desktop::base::Vmar vmar;
  const unsigned char *at = nullptr;
  uint64_t size = 0;

  // Where the file begins in the pageset: zero for a volume's file, but not for the archive's,
  // where one pageset holds every file and each file is a window onto it.
  uint64_t offset = 0;

  // The mapped length, which is the file rounded up to whole pages. The bytes between `size` and
  // this read as zero.
  uint64_t extent = 0;

  // Whether the kernel refused to map the window. For a writable window on a read-only mount this
  // is expected rather than a failure.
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

  mapped.pages = desktop::base::Pageset(placed.handles.pages.release());
  mapped.vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace,
                                             static_cast<size_t>(mapped.extent));
  // A writable window is refused when the handle lacks the write right, as a read-only mount's
  // handles do, so the kernel rather than the file system prevents writes to the system volume.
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

// The seal of the system volume the build made, as the boot archive records it, or empty if it
// cannot be read.
static std::string systemSeal() {
  try {
    auto pages = desktop::base::PagesetRef::bootArchive();
    auto extent = pages.size();
    auto reservation = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    auto at = reinterpret_cast<const void *>(
        reservation.map(pages, extent, desktop::MemoryPermissions::kRead,
                        desktop::MemoryCache::kWriteBack, 0, reservation.start()));

    desktop::BootArchive archive(at, extent);
    desktop::BootArchive::File seal;
    if (!archive.find("/Desktop/System/System.seal", seal)) {
      return {};
    }

    std::string text(static_cast<const char *>(seal.data), seal.size);
    while (!text.empty() && isspace(static_cast<unsigned char>(text.back()))) {
      text.pop_back();
    }
    return text;
  } catch (const std::exception &) {
    return {};
  }
}

// Walks the volume the build made and reads a file from it.
//
// Everything here is a capability rather than a path: mounting yields a directory and a directory
// yields its entries, so reaching Sectors.txt takes three opens and cannot reach anywhere else.
static desktop::base::Task fileSystemCaller(desktop::base::Executor &executor,
                                            desktop::rpc::FileSystem::Client &fileSystem,
                                            int &failures) {
  // Find the system disk by asking. Volumes are named by the order the partition layer found them,
  // which follows the order this machine's transports report devices and differs between machines.
  // The seal the boot archive records is what the namespace chooses it by.
  auto wanted = systemSeal();
  constexpr unsigned kVolumesLookedAt = 8;

  std::string source;
  for (unsigned index = 0; index < kVolumesLookedAt; ++index) {
    char name[sizeof("volume/00")];
    snprintf(name, sizeof(name), "volume/%u", index);

    auto probeRequest = fileSystem.probeRequest();
    probeRequest.setSource(name);

    auto probed = co_await probeRequest.send();
    if (probed.ok() && probed.results().getRecognised() && !wanted.empty() &&
        (wanted == probed.results().getSeal().cStr())) {
      source = name;
      break;
    }
  }

  if (source.empty()) {
    debugf("  no volume is sealed as %s.\n", wanted.c_str());
    ++failures;
    executor.stop();
    co_return;
  }

  // Read-only, as the namespace mounted it.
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

  // The namespace names mount points after the label, so a volume must return one.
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

  desktop::base::rpc::Client rootTransport(executor, mounted.handles.root.take(),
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

  // A long name spanning several records and a name mtools stored as 8.3 must both come back as
  // written.
  auto testRequest = root.openDirectoryRequest();
  testRequest.setName("Test");

  auto test = co_await testRequest.send();
  if (!test.ok()) {
    debugf("  opening Desktop/Test failed with %ld.\n", static_cast<long>(test.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client testTransport(executor, test.handles.directory.take(),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client testDirectory(testTransport);
  testTransport.start();

  // This name must come from a long name record: the short name beside it is SECTORS TXT, upper
  // case and space padded.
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

  desktop::base::rpc::Client fileTransport(executor, opened.handles.file.take(),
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

  // Every byte. Seventy-five pages is five fault runs, so five pager requests and the disk reads
  // behind them; a wrong byte means the fetch path put the volume's bytes in the wrong place. No
  // system calls are made: the first touch in a run faults, and the rest of the run is mapped by
  // the time it returns.
  uint32_t wrong = 0;
  for (uint64_t index = 0; index < mapped.size; ++index) {
    if (mapped.at[index] != expectedByte(index)) {
      ++wrong;
    }
  }

  debugf("  Sectors.txt maps %llu bytes, %u of them wrong.\n",
         static_cast<unsigned long long>(mapped.size), wrong);
  failures += wrong != 0;

  // Offsets aligned to nothing: not the sector size, the format's block size or the page size. Code
  // that assumes alignment works on aligned ranges, so these are unaligned.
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

  // The same file, in a case nobody wrote it in. Name lookup ignores case in every format (it is
  // done once, in library/filesystem), so a byte comparison would have answered kNotFound.
  auto shouted = testDirectory.openRequest();
  shouted.setName("SECTORS.TXT");

  auto again = co_await shouted.send();
  if (!again.ok()) {
    debugf("  opening SECTORS.TXT failed with %ld.\n", static_cast<long>(again.status()));
    ++failures;
  } else {
    desktop::base::rpc::Client againTransport(executor, again.handles.file.take(),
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

    againTransport.close();
  }

  // Directory lookup ignores case too: the volume holds "Test".
  auto lowered = root.openDirectoryRequest();
  lowered.setName("tEST");

  auto folded = co_await lowered.send();
  debugf("  opening the root's tEST said %ld.\n", static_cast<long>(folded.status()));
  if (!folded.ok()) {
    ++failures;
  } else {
    desktop::base::handleClose(folded.handles.directory.release());
  }

  // A name the directory does not hold is refused.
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

// The build's writable volume is labeled Data. Its mount point can be qualified when labels clash.
constexpr const char *kDataVolume = "Data";

// The expected byte at an offset of the file the test writes.
//
// A pattern rather than a constant, so a page written to the wrong place, a run written twice or a
// page of zeroes shows up as a mismatch.
static unsigned char writtenByte(uint64_t offset) {
  return static_cast<unsigned char>((offset * 31 + (offset >> 8) * 7 + 1) & 0xff);
}

// What a volume's first blocks say: its label, and how far it has been written.
//
// This is the only place a test decodes the format itself. Reading a file back through the file
// system reads the cache it was written into, which says nothing about the disk; reading the block
// the format names does. The mount table identifies the source, and the label checks that it is
// the build's data format.
struct VolumeHead {
  std::string label;
  uint64_t generation = 0;

  bool ok() const { return generation != 0; }
};

// Reads a run of a volume's blocks into a buffer the caller owns.
// Reads a volume's label and generation from its first blocks.
//
// Block zero is the superblock and never changes; the four after it are the checkpoint slots, used
// in turn. The newest generation with a valid checksum is the volume's state, as a mount decides.
// This skips the checksum, since it checks that a commit happened, not that it was sound. See
// services/storage.md.
static desktop::base::Async<VolumeHead> readVolumeHead(desktop::rpc::Block::Client &block) {
  constexpr uint64_t kBlock = 4096;
  constexpr unsigned kSlots = 4;
  VolumeHead described;

  LentBuffer buffer;
  if (!co_await borrowBuffer(block, kBlock, buffer)) {
    co_return described;
  }
  const unsigned char *at = buffer.bytes;

  // Eight device blocks per format block.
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

// Creating, writing, growing and removing files on a writable volume.
//
// On the build's data volume, since /Desktop is the read-only system install. The last part checks
// that /Desktop is enforced read-only by the kernel.
static desktop::base::Task writableCaller(desktop::base::Executor &executor,
                                          desktop::rpc::Vfs::Client &vfs, int &failures) {
  // A little over two clusters at this volume's cluster size, so the chain is walked, and enough
  // pages that a write spans more than one fault run.
  constexpr uint64_t kWritten = 100000;
  constexpr const char *kName = "written.txt";
  constexpr const char *kDirectory = "made";

  auto got = co_await vfs.rootRequest().send();
  if (!got.ok()) {
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client rootTransport(executor, got.handles.root.take(),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  rootTransport.start();

  auto data =
      co_await desktop::vfs::openPath(executor, root, testDataRoot, got.results().getDevice());
  if (!data.ok() || !data.directory.valid()) {
    debugf("  walking to %s failed with %ld.\n", testDataRoot.c_str(),
           static_cast<long>(data.status));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client dataTransport(executor, std::move(data.directory),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client writable(dataTransport);
  dataTransport.start();

  // A leftover is possible when the scratch volume persists between boots.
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

  desktop::base::rpc::Client fileTransport(executor, created.handles.file.take(),
                                           desktop::rpc::File::kInterfaceId);
  desktop::rpc::File::Client file(fileTransport);
  fileTransport.start();

  // Sized before it is written, which allocates space on the volume. Growing it grows its pages, so
  // it is mapped afterwards.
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

  // The write is plain memory access: the first touch of each page faults, and this service is
  // asked where the bytes will go before the store completes.
  auto bytes = const_cast<unsigned char *>(mapped.at);
  for (uint64_t offset = 0; offset < kWritten; ++offset) {
    bytes[offset] = writtenByte(offset);
  }

  auto flushed = co_await file.flushRequest().send();
  if (!flushed.ok()) {
    debugf("  flushing %s failed with %ld.\n", kName, static_cast<long>(flushed.status()));
    ++failures;
  }

  // The volume's view, read from disk: a listing rereads the directory, so this is the record that
  // was written.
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

  // Read the volume as blocks rather than files: reading back through the file system reads the
  // cache the writes went into, which says nothing about the disk.
  //
  // Open the source of the selected mount, since another attached volume can have the same label.
  if (inode) {
    desktop::base::Channel volumes;
    if (openService("volumes", volumes) != desktop::SystemCallError::kSuccess) {
      ++failures;
    } else {
      desktop::base::rpc::Client volumesTransport(executor, std::move(volumes),
                                                  desktop::rpc::VolumeRegistry::kInterfaceId);
      desktop::rpc::VolumeRegistry::Client registry(volumesTransport);
      volumesTransport.start();

      auto openRequest = registry.openRequest();
      openRequest.setName(testDataSource.c_str());
      auto opened = co_await openRequest.send();
      if (!opened.ok()) {
        debugf("  opening the build's data source %s failed with %ld.\n", testDataSource.c_str(),
               static_cast<long>(opened.status()));
        ++failures;
      } else {
        desktop::base::rpc::Client blockTransport(executor, opened.handles.volume.take(),
                                                  desktop::rpc::Block::kInterfaceId);
        desktop::rpc::Block::Client block(blockTransport);
        blockTransport.start();

        auto described = co_await readVolumeHead(block);
        if (!described.ok() || described.label != kDataVolume) {
          debugf("  %s does not describe the build's data volume.\n", testDataSource.c_str());
          ++failures;
        } else {
          // The build writes generation one; a later checkpoint shows that the write reached the
          // volume rather than remaining only in the file system cache.
          debugf("  and %s is at checkpoint %llu, having been written as 1: %s.\n",
                 testDataSource.c_str(), static_cast<unsigned long long>(described.generation),
                 described.generation > 1 ? "committed" : "not committed");
          failures += described.generation <= 1;
        }
        blockTransport.stop();
      }

      volumesTransport.stop();
    }
  }

  // Opening it again yields the same pages, so this checks that a second reader sees what was
  // written, not that it reached the disk.
  auto reopenRequest = writable.openRequest();
  reopenRequest.setName(kName);

  auto reopened = co_await reopenRequest.send();
  if (!reopened.ok()) {
    ++failures;
  } else {
    desktop::base::rpc::Client againTransport(executor, reopened.handles.file.take(),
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

  // Directories: the same machinery over records rather than bytes.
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
      desktop::base::rpc::Client insideTransport(executor, inside.handles.directory.take(),
                                                 desktop::rpc::Directory::kInterfaceId);
      desktop::rpc::Directory::Client held(insideTransport);
      insideTransport.start();

      // A name too long for 8.3, so long name records are written and read back.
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

      // A directory that is not empty is refused rather than emptied.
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

  // The system volume, which none of this may change. It is refused at three layers: the service
  // refuses a name, the service refuses a length, and the kernel refuses a writable window, which a
  // bug in the first two cannot get around.
  auto system =
      co_await desktop::vfs::openPath(executor, root, "/Desktop/Test", got.results().getDevice());
  if (!system.ok() || !system.directory.valid()) {
    ++failures;
  } else {
    desktop::base::rpc::Client systemTransport(executor, std::move(system.directory),
                                               desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client protectedDirectory(systemTransport);
    systemTransport.start();

    auto refusedCreate = protectedDirectory.createRequest();
    refusedCreate.setName("nothing");
    refusedCreate.setDirectory(false);

    auto answer = co_await refusedCreate.send();
    debugf("  creating a file on the system volume said %ld.\n",
           static_cast<long>(answer.status()));
    failures += answer.ok() || (answer.status() != desktop::SystemCallError::kAccessDenied);

    auto refusedRemove = protectedDirectory.removeRequest();
    refusedRemove.setName("Sectors.txt");
    failures += (co_await refusedRemove.send()).ok();

    auto openRequest = protectedDirectory.openRequest();
    openRequest.setName("Sectors.txt");

    auto opened = co_await openRequest.send();
    if (!opened.ok()) {
      ++failures;
    } else {
      desktop::base::rpc::Client protectedTransport(executor, opened.handles.file.take(),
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

// <filesystem> and <fstream>, which user mode has because _LIBCPP_HAS_FILESYSTEM is on (see
// external/libcxx-user/meson.build). useWritableFiles checks the filesystem RPC and useToybox the
// POSIX calls; this checks the standard library over them.
//
// The two missing operations are checked rather than skipped. Links are ENOSYS because Directory in
// services/filesystem.capnp has no operation that makes one, so this test fails once one is added.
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

  // On the build's writable data volume. Remove leftovers from boots where it persisted.
  const fs::path root = onTestData("/stdfs");
  std::error_code ec;
  fs::remove_all(root, ec);

  if (!check(fs::create_directory(root, ec) && !ec, "create_directory", ec)) {
    return failures;
  }

  // The streams: with the switch off, <fstream> is an empty header and there is no std::ofstream.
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

  // Both directions. Times are stored in whole seconds, so a written value reads back truncated.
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

  // current_path depends on pathconf: mlibc answers _PC_PATH_MAX only because
  // tools/mlibc-overlay.py adds it, and libc++ reports EINVAL rather than falling back to PATH_MAX.
  // absolute() depends on it too, so both are checked.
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

  ec.clear();
  fs::create_symlink("a.txt", root / "link", ec);
  check(!ec && fs::is_symlink(fs::symlink_status(root / "link", ec)) &&
            (fs::read_symlink(root / "link", ec) == "a.txt") &&
            fs::equivalent(root / "link", root / "a.txt", ec) && !ec,
        "create_symlink", ec);

  // The missing operation: ENOSYS from the missing Link sysdep, which has no RPC to call.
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
  check(!ec && (removed == 8), "remove_all", ec);

  return failures;
}

// Writing to the build's scratch data volume.
static int useWritableFiles() {
  debugf("Writing to a volume:\n");

  desktop::base::Channel channel;
  if (auto status = openService("vfs", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"vfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);

  transport.start();
  executor.spawn(writableCaller(executor, vfs, failures));
  executor.run();

  transport.close();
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
    timer.setAfter(std::chrono::microseconds(kStep));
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

// Reads the changes after `seen`, which must already be available, and compares them with `wanted`.
// Returns the count to watch from next, or `seen` when the answer was wrong.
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

// Directory change notification: a parked watch is woken by a change, each operation reports what
// it should, a caller that fell behind is told so, and a removed directory reports that it is gone.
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

  desktop::base::rpc::Client rootTransport(executor, got.handles.root.take(),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  rootTransport.start();

  // Made once and kept: the user volume keeps writes across boots, so a previous run's files are
  // removed rather than the directory being recreated.
  (void)::mkdir(kPath, 0700);
  for (const char *leftover : {"a", "a.new", "b", "gone", "twice/inside", "twice"}) {
    (void)std::remove((std::string(kPath) + "/" + leftover).c_str());
  }
  for (unsigned index = 0; index < 20; ++index) {
    (void)std::remove((std::string(kPath) + "/n" + std::to_string(index)).c_str());
  }

  auto opened = co_await desktop::vfs::openPath(executor, root, kPath, got.results().getDevice());
  if (!opened.ok() || !opened.directory.valid()) {
    debugf("  walking to %s failed with %ld.\n", kPath, static_cast<long>(opened.status));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, std::move(opened.directory),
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
    timer.setAfter(std::chrono::microseconds(20000));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    co_return true;
  };

  // A watch requested before any change waits for one.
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

  // Writing through a mapping is reported when it is written back, and setting the length first is
  // reported as the same change.
  {
    auto request = directory.openRequest();
    request.setName("a");
    auto reached = co_await request.send();
    if (!reached.ok()) {
      ++failures;
    } else {
      desktop::base::rpc::Client fileTransport(executor, reached.handles.file.take(),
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

  // Renaming onto an existing name replaces it only when asked to, and a watcher sees the name
  // changed rather than removed.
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

  // The same through the C library, which is how editors and the settings library save: close
  // writes the file back, and rename() replaces it in one request.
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

  // A watcher more changes behind than a directory remembers is told it missed some.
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

    // A count the directory never issued is answered at once, as incomplete.
    Watched ahead;
    executor.spawn(watchOnce(directory, seen + 100, ahead));
    if (!co_await answeredWithin(executor, ahead, kPatience) || !ahead.ok() || ahead.complete ||
        (ahead.count != seen)) {
      debugf("  a watcher ahead of the directory was not told so.\n");
      ++failures;
    }
  }

  // Two opens of one directory are the same directory: a change through either channel is listed
  // and reported through the other.
  if (co_await create("twice", true)) {
    desktop::base::Channel opened[2];
    auto openTwice = [&](unsigned which) -> desktop::base::Task {
      auto request = directory.openDirectoryRequest();
      request.setName("twice");
      auto reached = co_await request.send();
      if (reached.ok()) {
        opened[which] = reached.handles.directory.take();
      }
    };
    executor.spawn(openTwice(0));
    executor.spawn(openTwice(1));
    for (unsigned waited = 0; (!opened[0].valid() || !opened[1].valid()) && (waited < 200);
         ++waited) {
      (void)co_await pause();
    }

    if (!opened[0].valid() || !opened[1].valid()) {
      debugf("  opening a directory twice at once did not answer.\n");
      ++failures;
    } else {
      desktop::base::rpc::Client firstTransport(executor, std::move(opened[0]),
                                                desktop::rpc::Directory::kInterfaceId);
      desktop::rpc::Directory::Client first(firstTransport);
      firstTransport.start();
      desktop::base::rpc::Client secondTransport(executor, std::move(opened[1]),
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
      firstTransport.close();
      secondTransport.close();
    }
    (void)co_await remove("twice");
  }

  // A directory removed while watched reports that it is gone.
  if (co_await create("gone", true)) {
    auto request = directory.openDirectoryRequest();
    request.setName("gone");
    auto reached = co_await request.send();
    if (!reached.ok()) {
      ++failures;
    } else {
      desktop::base::rpc::Client goneTransport(executor, reached.handles.directory.take(),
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

  desktop::base::Channel channel;
  if (auto status = openService("vfs", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"vfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);

  transport.start();
  executor.spawn(watchCaller(executor, vfs, failures));
  executor.run();

  transport.close();
  return failures;
}

// Follows a path whose directories do not exist yet through each way the file at its end can
// change. The watch settles, so each step below should produce exactly one call.
static desktop::base::Task followCaller(desktop::base::Executor &executor, int &failures) {
  const std::string top = "/Home/follow-test";
  const std::string parent = top + "/a/b";
  const std::string leaf = parent + "/leaf.toml";

  // Left by an earlier boot, since the user volume keeps its writes.
  for (const auto &stale : {leaf, leaf + ".new", parent + "/other.txt", parent, top + "/a", top}) {
    (void)std::remove(stale.c_str());
  }

  unsigned calls = 0;
  auto timer = desktop::base::Timer::create();
  auto sleep = [&](uint64_t microseconds) -> desktop::base::Async<bool> {
    timer.setAfter(std::chrono::microseconds(microseconds));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    co_return true;
  };

  // Waits for the count to reach `wanted`, then a little longer to check it goes no further.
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

// Follows a directory's contents, as a file browser does: every name in it, but not the names in
// the directories inside it.
static desktop::base::Task followContentsCaller(desktop::base::Executor &executor, int &failures) {
  const std::string folder = "/Home/follow-contents";
  for (const auto &stale : {folder + "/inner/deep.txt", folder + "/inner", folder + "/one.txt",
                            folder + "/two.txt", folder}) {
    (void)std::remove(stale.c_str());
  }

  unsigned calls = 0;
  auto timer = desktop::base::Timer::create();
  auto sleep = [&](uint64_t microseconds) -> desktop::base::Async<bool> {
    timer.setAfter(std::chrono::microseconds(microseconds));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    co_return true;
  };
  auto expect = [&](unsigned wanted, const char *after) -> desktop::base::Async<bool> {
    for (unsigned waited = 0; (calls < wanted) && (waited < 200); ++waited) {
      (void)co_await sleep(10000);
    }
    (void)co_await sleep(300000);
    if (calls != wanted) {
      debugf("  after %s, the contents watch was called %u time(s), not %u.\n", after, calls,
             wanted);
      ++failures;
      calls = wanted;
    }
    co_return true;
  };
  auto write = [](const std::string &path, const char *text) {
    std::ofstream file(path, std::ios::trunc);
    file << text;
  };

  auto watch = std::make_unique<desktop::vfs::PathWatch>(
      executor, folder, [&calls] { ++calls; }, 100000, desktop::vfs::PathWatch::Scope::kContents);
  (void)co_await expect(0, "starting with no directory");

  ::mkdir(folder.c_str(), 0700);
  (void)co_await expect(1, "making the directory");

  write(folder + "/one.txt", "one");
  (void)co_await expect(2, "writing a file in it");

  if (::rename((folder + "/one.txt").c_str(), (folder + "/two.txt").c_str())) {
    ++failures;
  }
  (void)co_await expect(3, "renaming that file");

  ::mkdir((folder + "/inner").c_str(), 0700);
  (void)co_await expect(4, "making a directory in it");

  write(folder + "/inner/deep.txt", "deep");
  (void)co_await expect(4, "writing a file a level down");

  (void)std::remove((folder + "/inner/deep.txt").c_str());
  (void)std::remove((folder + "/inner").c_str());
  (void)std::remove((folder + "/two.txt").c_str());
  (void)co_await expect(5, "emptying it");

  (void)std::remove(folder.c_str());
  (void)co_await expect(6, "removing it");

  watch.reset();
  ::mkdir(folder.c_str(), 0700);
  (void)co_await expect(6, "destroying the watch");
  (void)std::remove(folder.c_str());
  executor.stop();
}

static int followsPaths() {
  debugf("Following a path:\n");

  int failures = 0;
  for (auto caller : {followCaller, followContentsCaller}) {
    desktop::base::Executor executor;
    if (!executor.valid()) {
      return 1;
    }
    executor.spawn(caller(executor, failures));
    executor.run();
  }
  return failures;
}

// Flushing every volume to its device, the middle step of a clean stop.
//
// Checks that the namespace asks every mounted format and each one answers: the counts must add up
// to the mounts the service reports, with no failures. It writes first so at least one volume has
// something to flush, and flushes twice because a flush with nothing dirty must still succeed. See
// services/power.md.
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

  desktop::base::Channel channel;
  if (auto status = openService("vfs", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"vfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);

  transport.start();
  executor.spawn(flushCaller(executor, vfs, failures));
  executor.run();

  transport.close();
  return failures;
}

// The child of the concurrent fill test. Every file is mapped, then touched from several threads
// released together, so DesktopFs has fills for different files, and for different runs of one
// file, in flight at once. A failed fill is a fault that ends this process, which is why it runs as
// a child: the parent sees the exit code.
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

  // One thread from each end, so the two faults on a file request different runs at once.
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

  desktop::base::Process child = launched.handles.process.take();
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

// Opens the plugin and calls the function in it that faults. The suite only watches this child
// die; what the fault report says is tools/faults.py's to check. Any exit code it returns means the
// fault did not happen.
static int openedObjectFaultChild() {
  auto *handle = dlopen("libtestplugin.so", RTLD_NOW);
  if (!handle) {
    desktop::base::logError("Opening libtestplugin.so failed: %s.", dlerror());
    return 1;
  }

  auto *fault = reinterpret_cast<void (*)()>(dlsym(handle, "pluginFault"));
  if (!fault) {
    desktop::base::logError("pluginFault was not found: %s.", dlerror());
    return 1;
  }

  fault();
  return 2;
}

// Recurses until it runs off the bottom of its thread's stack into the guard page below it. Named
// Child, like every function the suite means to fault in, so tools/faults.py passes over it.
//
// Never set; it gives the recursion a way out the compiler cannot rule out, so it is not refused as
// infinite.
static volatile bool StopOverflowing = false;

[[gnu::noinline]] static int overflowStackChild(int depth) {
  if (StopOverflowing) {
    return depth;
  }

  // Used after the call, so the recursion cannot become a loop.
  volatile char frame[512];
  frame[0] = static_cast<char>(depth);
  return overflowStackChild(depth + 1) + frame[0];
}

// Runs overflowStackChild on a thread with a small stack and a guard page, so the fault is in the
// thread stack reservation the base library labels; see desktop::base::stackVmar. Any exit code it
// returns means the overflow was not caught.
static int stackOverflowChild() {
  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, 64 * 1024);
  pthread_attr_setguardsize(&attributes, 4096);

  pthread_t thread;
  if (pthread_create(
          &thread, &attributes,
          [](void *) -> void * { return reinterpret_cast<void *>(overflowStackChild(0)); },
          nullptr)) {
    desktop::base::logError("Starting the overflowing thread failed.");
    return 1;
  }

  pthread_join(thread, nullptr);
  return 2;
}

// Writes a return instruction at `code`.
static void writeReturn(void *code) {
#if defined(__x86_64__)
  static constexpr uint8_t kReturn[] = {0xc3};
#elif defined(__aarch64__)
  static constexpr uint8_t kReturn[] = {0xc0, 0x03, 0x5f, 0xd6};
#endif

  memcpy(code, kReturn, sizeof(kReturn));
  __builtin___clear_cache(static_cast<char *>(code), static_cast<char *>(code) + sizeof(kReturn));
}

// Calls the return instruction at `code` in memory that must not be executable, so the call should
// end the process with a fetch fault; returning means it ran. The line logged first is how
// tools/faults.py tells this fault from one the suite did not mean.
[[gnu::noinline]] static int callChild(const char *kind, void *code) {
  desktop::base::logInfo("Calling %s memory at %p; the kernel should end this process.", kind,
                         code);
  reinterpret_cast<void (*)()>(code)();

  desktop::base::logError("Calling %s memory at %p returned.", kind, code);
  return 2;
}

static int executeChild(const char *kind, void *code) {
  writeReturn(code);
  return callChild(kind, code);
}

// The ways a heap comes by read/write memory, each run in its own child by executeChild. Any exit
// code this returns means the memory was executable or the variant could not be set up.
static int executeMemoryChild(const char *variant) {
  constexpr size_t kPageSize = 0x1000;

  if (!strcmp(variant, "malloc-small")) {
    return executeChild("a small malloc block's", malloc(64));
  }

  // Past mimalloc's huge block threshold, so the block has its own fresh pages, and far enough in
  // that the page holding the code is the first one touched.
  if (!strcmp(variant, "malloc-large")) {
    constexpr size_t kSize = 64 * 1024 * 1024;
    auto *block = static_cast<uint8_t *>(malloc(kSize));
    return block ? executeChild("a large malloc block's", block + kSize - kPageSize) : 1;
  }

  // From a thread other than the first, which may be running on another processor.
  if (!strcmp(variant, "malloc-thread")) {
    pthread_t thread;
    if (pthread_create(
            &thread, nullptr,
            [](void *) -> void * {
              return reinterpret_cast<void *>(static_cast<uintptr_t>(
                  executeChild("another thread's malloc block's", malloc(64))));
            },
            nullptr)) {
      return 1;
    }
    pthread_join(thread, nullptr);
    return 2;
  }

  uintptr_t region = 0;
  constexpr size_t kRegionSize = 16 * kPageSize;
  if (desktop::base::allocate(0, kRegionSize, desktop::MemoryPermissions::kReadWrite, &region) !=
      desktop::SystemCallError::kSuccess) {
    return 1;
  }
  auto *page = reinterpret_cast<uint8_t *>(region) + 8 * kPageSize;

  // Writing the code is the page's first touch.
  if (!strcmp(variant, "allocate-untouched")) {
    return executeChild("freshly allocated", page);
  }

  // Read first, so the page is produced by a read fault and only then written.
  if (!strcmp(variant, "allocate-read")) {
    if (*reinterpret_cast<volatile uint8_t *>(page + 64)) {
      return 1;
    }
    return executeChild("read-before-written", page);
  }

  // Every page written before the code, and the region's last page written after it too.
  if (!strcmp(variant, "allocate-written")) {
    memset(reinterpret_cast<void *>(region), 0x5a, kRegionSize);
    return executeChild("already written", page);
  }

  // Written, then made read-only, which rebuilds the entries.
  if (!strcmp(variant, "allocate-protected")) {
    writeReturn(page);
    if (desktop::base::protect(reinterpret_cast<uintptr_t>(page), kPageSize,
                               desktop::MemoryPermissions::kRead) !=
        desktop::SystemCallError::kSuccess) {
      return 1;
    }
    return callChild("read-only", page);
  }

  desktop::base::logError("No memory variant named %s.", variant);
  return 1;
}

// Launches TestSuite with `argument`, runs `watch` on it if given, and checks it exits with
// `expected`: -1 for a child the kernel ends for faulting, whose report is tools/faults.py's to
// check.
static desktop::base::Task childLauncher(desktop::base::Executor &executor,
                                         desktop::rpc::Loader::Client &loader, const char *argument,
                                         long expected, desktop::ChildOptions options,
                                         const std::function<int(desktop::LaunchedChild &)> &watch,
                                         int &failures) {
  auto request = loader.launchRequest();
  request.setName("TestSuite");
  auto arguments = request.initArguments(2);
  arguments.set(0, "TestSuite");
  arguments.set(1, argument);
  request.setDebug(options.debug);

  // The far end of the crash handler channel the child's exceptions arrive on, for `watch`.
  desktop::base::Channel crashes;
  if (options.crashHandler) {
    auto pair = desktop::base::Channel::create();
    request.handles.crashHandler = std::move(pair.first);
    crashes = std::move(pair.second);
  }

  auto launched = co_await request.send();
  if (!launched.ok()) {
    debugf("  launching TestSuite %s failed with %ld.\n", argument,
           static_cast<long>(launched.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
  desktop::base::Suspension suspension = launched.handles.suspension.take();

  // Blocking calls are fine here: nothing else runs on this executor once the launch has replied.
  // A watcher given a suspension closes it when it is ready for the child to run.
  if (watch) {
    desktop::LaunchedChild launch{child.handle(), crashes.handle(), suspension.release()};
    failures += watch(launch);
    if (launch.suspension.isValid()) {
      desktop::base::handleClose(launch.suspension);
    }
  }

  if (auto status = co_await desktop::base::Awaitable(executor, child.handle());
      status != desktop::SystemCallError::kSuccess) {
    debugf("  waiting for TestSuite %s failed with %ld.\n", argument, static_cast<long>(status));
    ++failures;
    executor.stop();
    co_return;
  }

  long code = 0;
  child.tryExitCode(&code);
  if (code != expected) {
    desktop::base::logError("TestSuite %s exited with %ld rather than %ld.", argument, code,
                            expected);
    ++failures;
  }

  executor.stop();
}

namespace desktop {
// Runs TestSuite with `argument` as a child; see childLauncher. Returns the number of failures.
int runTestSuiteChild(const char *argument, long expected, ChildOptions options,
                      const std::function<int(LaunchedChild &)> &watch) {
  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(childLauncher(executor, loader, argument, expected, options, watch, failures));
  executor.run();

  transport.close();
  return failures;
}
} // namespace desktop

// Runs a child the kernel should end for faulting.
static int runFaultingChild(const char *argument) {
  return desktop::runTestSuiteChild(argument, -1, {}, {});
}

// Faults the kernel's report should place in memory the Loader or the base library labelled: inside
// an object opened after start-up, which a report used to leave unlocatable, and in a thread
// stack's guard page. The reports themselves are read by tools/faults.py, not here; see
// library/loader.md.
static int faultsInLabelledMemory() {
  debugf("Faulting inside an opened object and off the end of a thread stack:\n");

  return runFaultingChild("--opened-object-fault") + runFaultingChild("--stack-overflow");
}

// Read/write memory is never executable, however it was allocated or first touched. Each variant
// calls code written into such memory in its own child, which the fetch should end; see
// executeMemoryChild. The suite runs the same code itself from read/execute memory first.
static int executesNoData() {
  debugf("Calling code written to read/write memory:\n");

  // The control: the same instruction, written the same way, runs once its page is made read and
  // execute. Without it a wrong encoding or a trapping cache flush would pass as a fetch fault.
  constexpr size_t kPageSize = 0x1000;
  uintptr_t region = 0;
  if (desktop::base::allocate(0, kPageSize, desktop::MemoryPermissions::kReadWriteExecute,
                              &region) != desktop::SystemCallError::kSuccess) {
    debugf("  allocating read/write/execute memory failed.\n");
    return 1;
  }
  writeReturn(reinterpret_cast<void *>(region));
  if (desktop::base::protect(region, kPageSize, desktop::MemoryPermissions::kReadExecute) !=
      desktop::SystemCallError::kSuccess) {
    debugf("  making the code read/execute failed.\n");
    return 1;
  }
  reinterpret_cast<void (*)()>(region)();
  desktop::base::release(region, kPageSize);

  int failures = 0;
  for (auto *argument :
       {"--execute=malloc-small", "--execute=malloc-large", "--execute=malloc-thread",
        "--execute=allocate-untouched", "--execute=allocate-read", "--execute=allocate-written",
        "--execute=allocate-protected"}) {
    failures += runFaultingChild(argument);
  }
  return failures;
}

// A breakpoint, and on x86_64 a single step, each end the child that raised it and nothing else.
// Neither is a fault, and ring three can raise both; see exceptionChild.
static int debugTrapsEndTheProcess() {
  debugf("Raising a breakpoint and a single step in ring three:\n");

  auto failures = runFaultingChild("--exception=breakpoint");
#if defined(__x86_64__)
  failures += runFaultingChild("--exception=trap-flag");
#endif
  return failures;
}

// Faults on eight cold compressed files on the system volume at once, two runs of each. DesktopFs
// serves each fill as its own coroutine, and each walks the file's tree through state the fills
// share; see services/desktopfs/desktopformat.h.
static int readsConcurrentFills() {
  debugf("Filling pages of several compressed files at once:\n");

  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(concurrentFillsLauncher(executor, loader, failures));
  executor.run();

  transport.close();
  return failures;
}

static int useFileSystem() {
  debugf("Reading a file off the volume:\n");

  // By the name the desktopfs manifest declares, the format of the system volume. The namespace
  // matches a volume to a format service by asking each one; this asks the service directly, since
  // it checks reading rather than matching. FAT is read the same way against the data volume, in
  // useWritableFiles.
  desktop::base::Channel channel;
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
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::FileSystem::kInterfaceId);
  desktop::rpc::FileSystem::Client fileSystem(transport);

  transport.start();
  executor.spawn(fileSystemCaller(executor, fileSystem, failures));
  executor.run();

  transport.close();
  return failures;
}

// Walks the namespace.
//
// Checks that the tree exists and that a path reaches into two mounted file systems without the
// caller knowing which format serves them. Every walk starts from a handle, so nothing here can
// reach outside what it was given.
static desktop::base::Task namespaceCaller(desktop::base::Executor &executor,
                                           desktop::rpc::Vfs::Client &vfs,
                                           const std::string &dataIdentifier, int &failures) {
  auto got = co_await vfs.rootRequest().send();
  if (!got.ok()) {
    debugf("  asking for the root failed with %ld.\n", static_cast<long>(got.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client rootTransport(executor, got.handles.root.take(),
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
  bool user = false;
  bool home = false;
  for (auto entry : listed.results().getEntries()) {
    auto kind = entry.getKind();
    printf("  %s%s\n", entry.getName().cStr(),
           (kind == ::Kind::DIRECTORY) ? "/" : ((kind == ::Kind::SYMLINK) ? "@" : ""));
    system = system || !strcmp(entry.getName().cStr(), "Desktop");
    volumes = volumes || !strcmp(entry.getName().cStr(), "Volumes");

    // /User and /Home are links rather than directories: the namespace points at where user state
    // lives rather than mounting the same volume twice.
    for (const char *name : {"User", "Home"}) {
      if (!strcmp(entry.getName().cStr(), name)) {
        (name[0] == 'U' ? user : home) = true;
        if (kind != ::Kind::SYMLINK) {
          debugf("  /%s is listed as kind %d rather than a link.\n", name, static_cast<int>(kind));
          ++failures;
        }
      }
    }
  }

  if (!system || !volumes || !user || !home) {
    debugf("  the root of the namespace is Desktop, Home, User and Volumes.\n");
    ++failures;
    executor.stop();
    co_return;
  }

  // /User's target must be a mounted volume. The volume can be named by the command line, and its
  // mount point can be qualified when another volume shares its label. /Home names the Home
  // directory through /User.
  std::string userTarget;
  std::string homeTarget;
  for (auto [name, target] : {std::pair{"User", &userTarget}, std::pair{"Home", &homeTarget}}) {
    auto request = root.readLinkRequest();
    request.setName(name);
    auto link = co_await request.send();
    if (!link.ok()) {
      debugf("  reading /%s as a link failed with %ld.\n", name, static_cast<long>(link.status()));
      ++failures;
    } else {
      *target = link.results().getTarget().cStr();
    }
  }

  if (homeTarget != "/User/Home") {
    debugf("  /Home names %s rather than /User/Home.\n", homeTarget.c_str());
    ++failures;
  }

  // A mount point is not a link.
  auto notLink = root.readLinkRequest();
  notLink.setName("Volumes");
  if ((co_await notLink.send()).status() != desktop::SystemCallError::kInvalid) {
    debugf("  /Volumes answered readLink as though it were a link.\n");
    ++failures;
  }

  // Walking through /Home lands on the user volume, since the walker follows both links; nothing
  // is mounted at /Home.
  {
    auto opened = co_await desktop::vfs::openPath(executor, root, "/Home", rootDevice);
    if (!opened.ok() || !opened.directory.valid()) {
      debugf("  walking to /Home failed with %ld.\n", static_cast<long>(opened.status));
      ++failures;
    } else {
      if (!opened.device || (opened.device == rootDevice)) {
        debugf("  walking to /Home did not cross onto the user volume.\n");
        ++failures;
      }
    }
  }

  // /Desktop is the system volume. A file on it has its own pageset and so begins at offset zero,
  // unlike an archive file, which is a window into the single archive pageset.
  struct {
    const char *path;
    bool folded;
  } const images[] = {{"/Desktop/Apps/TestSuite", false}, {"/desktop/apps/testsuite", true}};

  for (const auto &want : images) {
    auto opened = co_await desktop::vfs::openPath(executor, root, want.path, rootDevice);
    if (!opened.ok() || !opened.file.valid()) {
      debugf("  walking to %s failed with %ld.\n", want.path, static_cast<long>(opened.status));
      ++failures;
      continue;
    }

    if (!opened.device || (opened.device == rootDevice)) {
      debugf("  walking to %s did not cross onto the system volume.\n", want.path);
      ++failures;
    }

    desktop::base::rpc::Client transport(executor, std::move(opened.file),
                                         desktop::rpc::File::kInterfaceId);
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

    transport.close();
  }

  // /Desktop/Manifests holds only a directory and no files, which catches a directory walk that
  // mistakes "no files" for "no directory".
  auto nested = co_await desktop::vfs::openPath(executor, root,
                                                "/Desktop/Manifests/Packages/vfs.json", rootDevice);
  debugf("  walking to a manifest two directories down said %ld.\n",
         static_cast<long>(nested.status));
  if (!nested.ok() || !nested.file.valid()) {
    ++failures;
  }

  // The selected system volume is at /Desktop. Other copies may appear under /Volumes. The
  // build's data volume is present, although a shared label can qualify its mount point name.
  //
  // Nothing above distinguishes the two formats; each volume was mounted by whichever service
  // claimed it.
  auto volumesOpened = co_await desktop::vfs::openPath(executor, root, "/Volumes", rootDevice);
  if (!volumesOpened.ok() || !volumesOpened.directory.valid()) {
    debugf("  walking to /Volumes failed with %ld.\n", static_cast<long>(volumesOpened.status));
    ++failures;
    executor.stop();
    co_return;
  }
  if (volumesOpened.device != rootDevice) {
    debugf("  /Volumes does not belong to the namespace device.\n");
    ++failures;
  }

  desktop::base::rpc::Client volumesTransport(executor, std::move(volumesOpened.directory),
                                              desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client mounted(volumesTransport);
  volumesTransport.start();

  std::vector<std::string> mountNames;
  bool userMounted = false;
  bool mountsListed = true;
  uint32_t mountCursor = 0;
  for (;;) {
    auto mountsRequest = mounted.listRequest();
    mountsRequest.setCursor(mountCursor);
    auto mounts = co_await mountsRequest.send();
    if (!mounts.ok()) {
      mountsListed = false;
      break;
    }

    for (auto entry : mounts.results().getEntries()) {
      std::string_view name = entry.getName().cStr();
      mountNames.emplace_back(name);
      userMounted = userMounted || (userTarget == std::string("/Volumes/") + std::string(name));
    }

    if (!mounts.results().getMore()) {
      break;
    }
    mountCursor = mounts.results().getNext();
  }

  if (mountsListed && !userTarget.empty() && !userMounted) {
    debugf("  /User names %s rather than a mounted volume.\n", userTarget.c_str());
    ++failures;
  }

  auto mountedVolumes = co_await vfs.mountsRequest().send();
  if (!mountedVolumes.ok()) {
    debugf("  asking for mounted volume identities failed with %ld.\n",
           static_cast<long>(mountedVolumes.status()));
    ++failures;
  } else {
    bool ambiguous = false;
    for (auto mount : mountedVolumes.results().getMounts()) {
      if (std::string_view(mount.getIdentifier().cStr()) != dataIdentifier ||
          !std::string_view(mount.getTarget().cStr()).starts_with("/Volumes/")) {
        continue;
      }
      if (!testDataRoot.empty()) {
        debugf("  more than one volume has the build's data identity %s.\n",
               dataIdentifier.c_str());
        ++failures;
        testDataRoot.clear();
        ambiguous = true;
        break;
      }
      testDataRoot = mount.getTarget().cStr();
      testDataSource = mount.getSource().cStr();
    }
    if (testDataRoot.empty() && !ambiguous) {
      debugf("  /Volumes has no unique volume with the build's data identity %s.\n",
             dataIdentifier.c_str());
      ++failures;
    }
  }
  if (mountsListed && !testDataRoot.empty() &&
      std::find(mountNames.begin(), mountNames.end(), testDataRoot.substr(strlen("/Volumes/"))) ==
          mountNames.end()) {
    debugf("  /Volumes did not list the build's data volume at %s.\n", testDataRoot.c_str());
    ++failures;
  }

  volumesTransport.close();

  constexpr const char *path = "/Desktop/Test/Sectors.txt";
  auto sectors = co_await desktop::vfs::openPath(executor, root, path, rootDevice);
  if (!sectors.ok() || !sectors.file.valid()) {
    debugf("  walking to %s failed with %ld.\n", path, static_cast<long>(sectors.status));
    ++failures;
  } else {
    desktop::base::rpc::Client transport(executor, std::move(sectors.file),
                                         desktop::rpc::File::kInterfaceId);
    desktop::rpc::File::Client file(transport);
    transport.start();

    // An unaligned offset, as in the file system test, to check the read as well as the walk.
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

    transport.close();
  }

  // The two symbolic links beside that fixture, which reach the same file by another name. A
  // relative target continues from the link's directory and an absolute one restarts from the
  // walk's root, so they exercise different parts of the walker.
  for (const char *link : {"/Desktop/Test/Relative.txt", "/Desktop/Test/Absolute.txt"}) {
    const char *expected =
        !strcmp(link, "/Desktop/Test/Relative.txt") ? "Sectors.txt" : "/Desktop/Test/Sectors.txt";
    auto itself = co_await desktop::vfs::openPath(executor, root, link, rootDevice, false);
    if (!itself.ok() || !itself.symbolic || (itself.target != expected) || !itself.inode) {
      debugf("  a non-following walk to %s did not describe the link.\n", link);
      ++failures;
    }

    auto followed = co_await desktop::vfs::openPath(executor, root, link, rootDevice);
    if (!followed.ok() || !followed.file.valid()) {
      debugf("  walking to %s failed with %ld.\n", link, static_cast<long>(followed.status));
      ++failures;
      continue;
    }

    desktop::base::rpc::Client linkTransport(executor, std::move(followed.file),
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

    linkTransport.close();
  }

  // The walker refuses ".." rather than resolving it: a directory handle is the capability, and
  // there is nothing above the root for it to mean.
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

  // A program run from the volume through the namespace. Nothing is copied to start it: its
  // read-execute segments are windows onto the pageset the file system caches the file in, the same
  // one a reader would get, and its libraries come from the volume the same way.
  desktop::base::Channel loaderChannel;
  if (auto status = openService("loader", loaderChannel);
      status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    ++failures;
  } else {
    desktop::base::rpc::Client loaderTransport(executor, std::move(loaderChannel),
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
      auto process = started.handles.process.release();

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

    loaderTransport.close();
  }

  rootTransport.stop();
  desktop::base::handleClose(got.handles.root.release());
  executor.stop();
  co_return;
}

static int useNamespace() {
  debugf("Walking the namespace:\n");

  desktop::settings::Diagnostic diagnostic;
  auto boot = desktop::settings::domain::open({}, "system.boot", diagnostic);
  const auto *userVolume = boot ? boot->get("userVolume") : nullptr;
  if (!userVolume || !userVolume->isString() || userVolume->asString().empty()) {
    desktop::base::logError("The installed boot settings have no user volume identity: %s.",
                            diagnostic.format().c_str());
    return 1;
  }
  const std::string dataIdentifier = userVolume->asString();

  desktop::base::Channel channel;
  if (auto status = openService("vfs", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"vfs\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(transport);

  transport.start();
  executor.spawn(namespaceCaller(executor, vfs, dataIdentifier, failures));
  executor.run();

  transport.close();
  return failures;
}

// Reads a file as a C program does.
//
// open() walks the namespace and maps the file; read() is a memcpy from that mapping and sends no
// message; lseek() is arithmetic. mmap() of the same descriptor maps the same pages, since a file
// is a single pageset.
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

  // The C library's path to the kernel's generator. A 256-byte result is the largest getentropy()
  // request, and two equal samples would mean a fixed or unfilled buffer. Logged as errors because
  // the PC's hardware device set has no entropy device, and this checks that getentropy works on a
  // real PC.
  unsigned char entropySamples[2][256] = {};
  if (getentropy(entropySamples[0], sizeof(entropySamples[0])) ||
      getentropy(entropySamples[1], sizeof(entropySamples[1]))) {
    desktop::base::logError("getentropy failed with errno %d.", errno);
    ++failures;
  } else if (!memcmp(entropySamples[0], entropySamples[1], sizeof(entropySamples[0]))) {
    desktop::base::logError("Two complete getentropy samples were identical.");
    ++failures;
  }

  // stat follows a symbolic link, while lstat and readlink stop at it. The link's inode and size
  // are its own rather than the target's, and readlink writes no terminator, including when the
  // buffer holds only a prefix.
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

  // An unaligned offset and length, as elsewhere for this file.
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

  // The position advanced by the amount read, so a second read continues rather than repeats.
  auto where = lseek(descriptor, 0, SEEK_CUR);
  auto expected = static_cast<long long>(kOffset) + static_cast<long long>(kLength);
  if (static_cast<long long>(where) != expected) {
    debugf("  the position is %lld, expecting %lld.\n", static_cast<long long>(where), expected);
    ++failures;
  }

  // At the end, a read returns nothing rather than failing.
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

  // The same file mapped: the same pages the reads above came from. A shared mapping is a window
  // onto the cache, so it shows what the file holds.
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

  // A directory opens, but its bytes cannot be read.
  //
  // POSIX allows opening a directory read-only, and open() must agree with openat(), which a
  // directory walk uses to descend: toybox's ls opens a directory named on the command line with
  // open() and everything below it with openat(). Reading one returns EISDIR.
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

  // An inode identifies something only within one file system. The namespace synthesizes "/Volumes"
  // and the system volume holds "/Desktop"; both use inode 2, so their distinct nonzero devices are
  // what keep the two roots from comparing equal.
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

  // /Home and its target are the same directory, so writing through either reaches the same file.
  // stat() identifies a file by (device, inode), and zsh compares that pair to decide whether it is
  // in $HOME.
  struct stat throughLink = {};
  struct stat throughVolume = {};
  char homeTarget[256] = {};
  auto homeTargetLength = readlink("/Home", homeTarget, sizeof(homeTarget));
  const std::string homeOnVolume =
      homeTargetLength > 0 && homeTargetLength < static_cast<ssize_t>(sizeof(homeTarget))
          ? std::string(homeTarget, homeTargetLength)
          : std::string();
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

  // lstat of /Home sees the namespace's link rather than the directory on the user volume: the link
  // a listing of / shows. The two stat() calls above still agree on the directory it names.
  struct stat homeLink = {};
  if (lstat("/Home", &homeLink) || !S_ISLNK(homeLink.st_mode) || !homeLink.st_ino ||
      (homeLink.st_dev != namespaceRoot.st_dev) || (homeOnVolume != "/User/Home")) {
    debugf("  /Home is not visible as the namespace's symbolic link.\n");
    ++failures;
  }

  // A path that names a directory (ending in a slash, "." or "..") resolves as though "." were
  // appended, so its last component is never the link. Not following applies to the last name the
  // caller wrote, and neither of these ends in the link.
  //
  // `ls -la` in the home directory depends on this: it lstat()s "." to decide whether to descend,
  // and a "." reported as a symbolic link made it list a single entry named ".".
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

  // The same question as toybox's directory walk asks it, from inside the directory the link names.
  // readlink() follows the name rather than the walk, so it does not see a link either.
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

    // getcwd() names the directory itself, through both links (/Home, then /User in its target),
    // as realpath() does.
    char inside[256] = {};
    char resolved[PATH_MAX] = {};
    if (!getcwd(inside, sizeof(inside)) || !realpath("/Home", resolved) ||
        strcmp(inside, resolved) || !strncmp(inside, "/Home", 5) || !strncmp(inside, "/User", 5)) {
      debugf("  getcwd() in /Home said %s, realpath() %s.\n", inside, resolved);
      ++failures;
    }
    if (chdir(here)) {
      debugf("  returning to %s said errno %d.\n", here, errno);
      ++failures;
    }
  }

  // A rename within one directory named two ways stays a rename, not a move across directories.
  if (!homeOnVolume.empty()) {
    const std::string before = "/Home/Renamed.tmp";
    const std::string after = homeOnVolume + "/Renamed.txt";
    int made = open(before.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if ((made < 0) || close(made) || ::rename(before.c_str(), after.c_str()) ||
        access("/Home/Renamed.txt", F_OK)) {
      debugf("  renaming %s to %s said errno %d.\n", before.c_str(), after.c_str(), errno);
      ++failures;
    }
    (void)unlink(before.c_str());
    (void)unlink(after.c_str());
  }

  // Writing through one path is readable through the other, which the shell depends on.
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

  // The startup file the image seeds the user volume with, which gives the shell a persistent
  // history. Read through the link, as zsh reads it.
  struct stat startup = {};
  if (stat("/Home/.zshrc", &startup) || !startup.st_size) {
    debugf("  /Home/.zshrc is not there for a shell to read.\n");
    ++failures;
  }

  if ((open("/Nothing/Here", O_RDONLY) >= 0) || (errno != ENOENT)) {
    debugf("  opening a name nothing holds should have said ENOENT.\n");
    ++failures;
  }

  // Every directory holds "." and "..". readdir reports the same identity as stat(), so d_ino of
  // "." is the directory's inode and d_ino of ".." its parent's.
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

  // The root is its own parent, so "/.." means "/" and an upward walk stops at the top.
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

  // The suite was started with no streams, so it has no terminal: modes are refused, not answered
  // by another program's window. terminalChild checks a real terminal's from inside one.
  struct termios attributes = {};
  errno = 0;
  if ((tcgetattr(STDIN_FILENO, &attributes) != -1) || (errno != ENOTTY)) {
    desktop::base::logError("A program with no terminal was given terminal modes (errno %d).",
                            errno);
    ++failures;
  }

  desktop::ObjectInfo self;
  if ((desktop::base::objectInfo(desktop::kCurrentProcess, &self) !=
       desktop::SystemCallError::kSuccess) ||
      (static_cast<uint64_t>(getpid()) != self.id) ||
      (static_cast<uint64_t>(getppid()) != self.process.parentId) || !self.id ||
      !self.process.parentId) {
    debugf("  process identity does not agree between libc and the kernel.\n");
    ++failures;
  }

  return failures;
}

// Snapshotting a volume and releasing the snapshot.
//
// On the data volume, since a snapshot is a write and /Desktop refuses writes. This checks what the
// running system can see (the name appears, the volume still reads, the name goes), not that the
// snapshot's blocks were retained and then reclaimed, which is not visible from inside and is
// checked afterwards by tools/mkdesktopfs.py --check.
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

  // Start with no snapshots, forgetting whatever earlier runs left.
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

  // The same name twice is refused, since a snapshot is reached by its name.
  auto again = fileSystem.snapshotRequest();
  again.setSource(source.c_str());
  again.setName(kKept);

  auto refused = co_await again.send();
  debugf("  keeping it under the same name said %ld.\n", static_cast<long>(refused.status()));
  if (refused.ok()) {
    ++failures;
  }

  // Writing still works while a root is held, which shows the allocator is not reusing blocks the
  // snapshot still references.
  std::string path = onTestData("/AfterTheSnapshot.txt");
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

  // What is written after the snapshot cannot be in it, so removing it frees its space at the next
  // commit rather than at the next sweep, with the root still held.
  {
    constexpr size_t kLength = 256 * 1024;
    auto root = onTestData("");
    auto before = freeBytes(root);
    auto large = onTestData("/AfterTheSnapshot.bin");
    auto probe = onTestData("/AfterTheSnapshot.probe");
    auto contents = std::string(kLength, 'n');

    auto descriptor = open(large.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    auto wrote = (descriptor >= 0) &&
                 (write(descriptor, contents.data(), kLength) == static_cast<ssize_t>(kLength)) &&
                 !fsync(descriptor);
    if (descriptor >= 0) {
      close(descriptor);
    }
    auto held = freeBytes(root);
    unlink(large.c_str());

    // A commit makes the removal's blocks reusable, and an fsync on the volume starts one.
    auto back = freeBytes(root);
    auto committing = open(probe.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    for (int attempt = 0; (attempt < 10) && (back + kLength / 2 < before); ++attempt) {
      if (committing >= 0) {
        (void)write(committing, "x", 1);
        (void)fsync(committing);
      }
      back = freeBytes(root);
    }
    if (committing >= 0) {
      close(committing);
    }
    unlink(probe.c_str());

    debugf("  a file written with a root held took %lld bytes and gave back %lld.\n",
           static_cast<long long>(before - held), static_cast<long long>(back - held));
    if (!wrote || (held + kLength / 2 > before) || (back + kLength / 2 < before)) {
      debugf("  removing a file written after the snapshot did not free its space.\n");
      ++failures;
    }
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

  // One snapshot is deliberately left behind. The loop at the top forgets it, so the next run
  // checks a root read from the volume rather than one held by the last transaction; in between,
  // the image the build leaves has blocks held by a snapshot, which tools/mkdesktopfs.py --check
  // must not report as a leak.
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

  desktop::base::Channel channel;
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
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::FileSystem::kInterfaceId);
  desktop::rpc::FileSystem::Client fileSystem(transport);

  transport.start();
  executor.spawn(snapshotCaller(executor, fileSystem, failures));
  executor.run();

  transport.close();
  return failures;
}

static int usePosixWrites() {
  debugf("Writing a file through the C library:\n");

  const std::string directory = onTestData("/posix");
  const std::string path = directory + "/written";
  const std::string renamed = directory + "/renamed";
  constexpr size_t kLength = 9000;

  int failures = 0;

  // Whatever a previous boot left, since the volume persists between boots.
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

  // The position advanced by what was written, and the file is as long as what was written.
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

  // Explicit and descriptor-based timestamps. Nanoseconds are accepted but desktopfs stores whole
  // seconds, and the open description is updated along with what a later stat() sees.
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

  // Read back through a separate descriptor, which shares the same pages: a file has one set of
  // pages however many descriptors have it open.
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

  // Shorter, then longer again. The regrown part reads as zeroes, since the bytes past the old end
  // were never written.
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

    // Through a shared writable mapping, which maps the same pages the descriptor reads.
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

      // Read through the descriptor rather than the mapping; they share pages. pread() is not used
      // because the C library has no sysdep for it.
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

  // Renaming within the directory, and what rename refuses.
  if (rename(path.c_str(), renamed.c_str())) {
    debugf("  rename said errno %d.\n", errno);
    ++failures;
  }

  struct stat gone = {};
  failures += !stat(path.c_str(), &gone);
  failures += stat(renamed.c_str(), &gone) != 0;

  auto across = onTestData("/elsewhere");
  errno = 0;
  failures += !rename(renamed.c_str(), across.c_str()) || (errno != EXDEV);

  // A non-empty directory is refused, and the same call succeeds once it is empty.
  errno = 0;
  failures += !rmdir(directory.c_str());
  failures += unlink(renamed.c_str()) != 0;
  failures += rmdir(directory.c_str()) != 0;

  // The system volume, which none of this may change.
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

// Signals a program raises at itself, which is all raise() and kill() can do here.
//
// The handler runs on the raising thread, and real handlers call into the C library: zsh's SIGWINCH
// handler asks for the new window size first. So this checks both that the handler ran and that it
// could use the descriptor table while running.
namespace {

int SignalsSeen = 0;
int SignalDescriptorAnswer = 0;

void countSignal(int signal) {
  SignalsSeen += 1;

  // The call a terminal handler makes first. The read this signal is delivered from holds the
  // descriptor table, and this acquires it again.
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

  // kill() naming this process is the same delivery. Other targets are not supported.
  failures += kill(getpid(), SIGUSR1) != 0;
  failures += SignalsSeen != 2;

  errno = 0;
  failures += kill(getpid() + 1000, SIGUSR1) != -1;
  failures += errno != ESRCH;

  // An ignored disposition is not a handler, so nothing runs.
  struct sigaction ignoring = {};
  ignoring.sa_handler = SIG_IGN;
  failures += sigaction(SIGUSR1, &ignoring, nullptr) != 0;
  failures += raise(SIGUSR1) != 0;
  failures += SignalsSeen != 2;

  // A signal whose default action is to do nothing is survivable with no handler, so a stray
  // SIGWINCH does not end a program.
  failures += raise(SIGWINCH) != 0;

  // sigaction reports what is installed, not what was requested next.
  struct sigaction reported = {};
  failures += sigaction(SIGUSR1, &previous, &reported) != 0;
  failures += reported.sa_handler != SIG_IGN;

  return failures;
}

// The byte at `at` of the contents writeLikeCp writes for `seed`.
static unsigned char patternAt(size_t at, unsigned seed) {
  return static_cast<unsigned char>((at * 31 + seed) & 0xff);
}

// Writes `length` bytes of `seed`'s pattern to a file the way toybox's cp does: O_TRUNC, then one
// write per 4 KB buffer, each growing the file. Returns zero, or the errno of the call that failed.
static int writeLikeCp(const std::string &path, size_t length, unsigned seed) {
  auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (descriptor < 0) {
    return errno;
  }

  std::vector<unsigned char> buffer(4096);
  auto error = 0;
  for (size_t done = 0; done < length;) {
    auto chunk = std::min(buffer.size(), length - done);
    for (size_t index = 0; index < chunk; ++index) {
      buffer[index] = patternAt(done + index, seed);
    }

    if (write(descriptor, buffer.data(), chunk) != static_cast<ssize_t>(chunk)) {
      error = errno ? errno : EIO;
      break;
    }
    done += chunk;
  }

  if (close(descriptor) && !error) {
    error = errno;
  }
  return error;
}

// Writes `length` bytes to a new file in 1 MB writes, for a file that only has to take up space.
// Each write that grows a file costs a round trip to the filesystem, and filling the test volume
// with writeLikeCp's 4 KB writes takes about three times as long. Returns zero, or the errno of the
// call that failed.
static int fillFile(const std::string &path, size_t length) {
  auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (descriptor < 0) {
    return errno;
  }

  std::vector<unsigned char> buffer(1024 * 1024, 0x5a);
  auto error = 0;
  for (size_t done = 0; done < length;) {
    auto chunk = std::min(buffer.size(), length - done);
    if (write(descriptor, buffer.data(), chunk) != static_cast<ssize_t>(chunk)) {
      error = errno ? errno : EIO;
      break;
    }
    done += chunk;
  }

  if (close(descriptor) && !error) {
    error = errno;
  }
  return error;
}

// Whether a file holds exactly what writeLikeCp wrote for `seed`.
static bool holdsPattern(const std::string &path, size_t length, unsigned seed) {
  auto descriptor = open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    return false;
  }

  std::vector<unsigned char> buffer(65536);
  size_t done = 0;
  auto matches = true;
  while (matches) {
    auto moved = read(descriptor, buffer.data(), buffer.size());
    if (moved <= 0) {
      matches = !moved && (done == length);
      break;
    }

    for (ssize_t index = 0; index < moved; ++index) {
      if (buffer[static_cast<size_t>(index)] !=
          patternAt(done + static_cast<size_t>(index), seed)) {
        matches = false;
        break;
      }
    }
    done += static_cast<size_t>(moved);
  }

  close(descriptor);
  return matches;
}

// Replacing a file's contents the way cp does. Truncating leaves the file's old pages in the cache,
// and a write fault on the first of them asks to write every one after it as well, past the new end
// of the file; those must not become writable without blocks behind them.
static int overwritesFiles() {
  debugf("Overwriting a file:\n");

  const std::string directory = onTestData("/overwrite");
  const std::string path = directory + "/file";
  constexpr size_t kLength = 800 * 1024 + 123;

  unlink(path.c_str());
  rmdir(directory.c_str());
  if (mkdir(directory.c_str(), 0755)) {
    debugf("  mkdir said errno %d.\n", errno);
    return 1;
  }

  int failures = 0;
  for (unsigned seed = 1; seed <= 3; ++seed) {
    if (auto error = writeLikeCp(path, kLength, seed)) {
      debugf("  writing it with pattern %u said errno %d.\n", seed, error);
      ++failures;
    } else if (!holdsPattern(path, kLength, seed)) {
      debugf("  it does not read back as pattern %u.\n", seed);
      ++failures;
    }
  }

  // Shorter than before, so the old contents' pages extend past the new end throughout.
  if (auto error = writeLikeCp(path, kLength / 3, 4)) {
    debugf("  writing a shorter file over it said errno %d.\n", error);
    ++failures;
  } else if (!holdsPattern(path, kLength / 3, 4)) {
    debugf("  the shorter file does not read back.\n");
    ++failures;
  }

  failures += unlink(path.c_str()) != 0;
  failures += rmdir(directory.c_str()) != 0;
  return failures;
}

// A store through a mapping into the page a file's old length ended in, after the file grew within
// that page. Growing drops the library's record that the page was granted, so the kernel must stop
// treating it as granted too: otherwise the store dirties the page without asking, and writeback,
// which collects only what the library recorded, never writes it.
//
// The page has to be granted and clean when the file grows. A write fault asks for the faulting
// page and every present page after it, so a store to the first page grants the second, and
// collecting the first leaves the second's grant. Shrinking afterwards discards the page the new
// end is in, so reading it back reads what reached the volume rather than the cached page.
// Two threads creating files in one directory at once, then removing them at once. Each change
// reads the directory's records and writes them back, so two interleaved would leave only the
// second one's change: a missing name, or a removed one back again.
static int namesFilesCreatedAtOnce() {
  debugf("Creating and removing files in one directory from two threads:\n");

  constexpr int kEach = 50;
  const auto directory = onTestData("/created-at-once");
  mkdir(directory.c_str(), 0755);
  auto pathFor = [&](int thread, int index) {
    return directory + "/" + std::to_string(thread) + "-" + std::to_string(index);
  };

  std::atomic<int> failures{0};
  auto both = [&](auto &&each) {
    std::thread other([&] { each(1); });
    each(0);
    other.join();
  };

  both([&](int thread) {
    for (int index = 0; index < kEach; ++index) {
      auto descriptor = open(pathFor(thread, index).c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
      if (descriptor < 0) {
        ++failures;
        continue;
      }
      close(descriptor);
    }
  });

  auto listed = [&] {
    int count = 0;
    if (auto *opened = opendir(directory.c_str())) {
      while (auto *entry = readdir(opened)) {
        count += entry->d_name[0] != '.';
      }
      closedir(opened);
    }
    return count;
  };

  int missing = 0;
  for (int thread = 0; thread < 2; ++thread) {
    for (int index = 0; index < kEach; ++index) {
      struct stat status{};
      missing += stat(pathFor(thread, index).c_str(), &status) != 0;
    }
  }

  auto created = listed();
  if (missing || (created != 2 * kEach)) {
    debugf("  %d of %d names are missing, and the directory lists %d.\n", missing, 2 * kEach,
           created);
    failures += missing + 1;
  }

  both([&](int thread) {
    for (int index = 0; index < kEach; ++index) {
      failures += unlink(pathFor(thread, index).c_str()) != 0;
    }
  });

  auto left = listed();
  if (left) {
    debugf("  the directory still lists %d name(s) after every one was removed.\n", left);
    failures += left;
  }

  failures += rmdir(directory.c_str()) != 0;
  return failures;
}

// Small files written and synced while another thread keeps commits in flight, checked by the
// next boot. A commit publishes the volume as it was when the commit started, and a change made
// while it writes is the next commit's. If the change were forgotten instead, a file whose data
// settled during a commit would be published with its length and none of its bytes, and read back
// after a reboot as zeroes. Only a later boot reads the committed tree rather than this session's
// copy of it, so each run checks the files the last one left, as useSnapshots does, and leaves new
// ones.
//
// Half of those are touched first, and committed before anything reads them: a change to a file's
// time alone, made without its block list loaded, must publish the blocks it had.
static int keepsWritesRacingCommits() {
  debugf("Keeping writes synced while commits are in flight:\n");

  constexpr int kFiles = 100;
  const auto directory = onTestData("/racing-commits");
  auto pathFor = [&](int index) { return directory + "/" + std::to_string(index); };
  auto contentsFor = [](int index) {
    return "file " + std::to_string(index) + " of the racing commits test\n";
  };

  mkdir(directory.c_str(), 0755);
  const auto churnPath = directory + "/churn";
  auto churn = open(churnPath.c_str(), O_CREAT | O_RDWR, 0644);
  if (churn < 0) {
    debugf("  creating %s said errno %d.\n", churnPath.c_str(), errno);
    return 1;
  }

  int failures = 0;
  for (int index = 0; index < kFiles; index += 2) {
    (void)utimensat(AT_FDCWD, pathFor(index).c_str(), nullptr, 0);
  }

  failures += (write(churn, "c", 1) != 1) || (fsync(churn) != 0);

  int found = 0;
  for (int index = 0; index < kFiles; ++index) {
    auto path = pathFor(index);
    auto descriptor = open(path.c_str(), O_RDONLY);
    if (descriptor < 0) {
      continue;
    }

    ++found;
    auto wanted = contentsFor(index);
    std::string got(wanted.size() + 1, '\0');
    auto count = read(descriptor, got.data(), got.size());
    close(descriptor);
    if ((count != static_cast<ssize_t>(wanted.size())) || (got.compare(0, count, wanted) != 0)) {
      debugf("  %s read back %zd byte(s) that are not what the last run wrote.\n", path.c_str(),
             count);
      ++failures;
    }
  }

  debugf("  %d file(s) the last run left read back.\n", found);

  // Every fsync commits, so syncing one file over and over keeps a commit writing for most of the
  // time the files below are written.
  std::atomic<bool> stop{false};
  std::atomic<bool> churned{true};
  std::thread committing([&] {
    std::string block(4096, 'c');
    for (uint64_t round = 0; !stop.load(); ++round) {
      auto at = static_cast<off_t>((round % 16) * block.size());
      if ((pwrite(churn, block.data(), block.size(), at) != static_cast<ssize_t>(block.size())) ||
          (fsync(churn) != 0)) {
        churned = false;
        return;
      }
    }
  });

  for (int index = 0; index < kFiles; ++index) {
    auto path = pathFor(index);
    auto contents = contentsFor(index);
    auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (descriptor < 0) {
      debugf("  creating %s said errno %d.\n", path.c_str(), errno);
      ++failures;
      break;
    }

    failures += write(descriptor, contents.data(), contents.size()) !=
                static_cast<ssize_t>(contents.size());
    failures += fsync(descriptor) != 0;
    failures += close(descriptor) != 0;
  }

  stop = true;
  committing.join();
  if (!churned) {
    debugf("  writing and syncing %s failed.\n", churnPath.c_str());
    ++failures;
  }

  close(churn);
  failures += unlink(churnPath.c_str()) != 0;
  return failures;
}

static int writesThroughAGrownMapping() {
  debugf("Storing through a mapping into a file that grew:\n");

  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kLength = kPageSize + 100;
  constexpr size_t kGrown = kPageSize + 2000;
  constexpr size_t kStored = kPageSize + 1000;
  constexpr size_t kShrunk = kPageSize + 1500;
  constexpr unsigned char kValue = 0xa7;

  const std::string path = onTestData("/grown-mapping");
  unlink(path.c_str());

  auto descriptor = open(path.c_str(), O_CREAT | O_RDWR, 0644);
  if (descriptor < 0) {
    debugf("  open with O_CREAT said errno %d.\n", errno);
    return 1;
  }

  int failures = 0;
  std::vector<unsigned char> contents(kLength);
  for (size_t index = 0; index < kLength; ++index) {
    contents[index] = static_cast<unsigned char>(index * 7 + 1);
  }
  failures += write(descriptor, contents.data(), kLength) != static_cast<ssize_t>(kLength);
  failures += fsync(descriptor) != 0;

  auto window = mmap(nullptr, 2 * kPageSize, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
  if (window == MAP_FAILED) {
    debugf("  mmap said errno %d.\n", errno);
    close(descriptor);
    unlink(path.c_str());
    return failures + 1;
  }

  auto bytes = static_cast<volatile unsigned char *>(window);
  failures += (bytes[0] != contents[0]) || (bytes[kLength - 1] != contents[kLength - 1]);
  bytes[0] = contents[0];
  failures += fsync(descriptor) != 0;

  failures += ftruncate(descriptor, kGrown) != 0;
  bytes[kStored] = kValue;
  failures += fsync(descriptor) != 0;
  munmap(window, 2 * kPageSize);

  failures += ftruncate(descriptor, kShrunk) != 0;

  unsigned char seen = 0;
  failures +=
      lseek(descriptor, static_cast<off_t>(kStored), SEEK_SET) != static_cast<off_t>(kStored);
  failures += ::read(descriptor, &seen, 1) != 1;
  debugf("  the store reached the volume: %s.\n", (seen == kValue) ? "yes" : "no");
  failures += seen != kValue;

  // The bytes the page held before the file grew, which came back from the volume with it.
  std::vector<unsigned char> before(kLength - kPageSize);
  failures +=
      lseek(descriptor, static_cast<off_t>(kPageSize), SEEK_SET) != static_cast<off_t>(kPageSize);
  failures +=
      ::read(descriptor, before.data(), before.size()) != static_cast<ssize_t>(before.size());
  failures += memcmp(before.data(), contents.data() + kPageSize, before.size()) != 0;

  failures += close(descriptor) != 0;
  failures += unlink(path.c_str()) != 0;
  return failures;
}

// Forgets every snapshot of the test data volume, then keeps one named `keep` unless it is null.
static desktop::base::Task resetSnapshots(desktop::base::Executor &executor,
                                          desktop::rpc::FileSystem::Client &fileSystem,
                                          const char *keep, int &failures) {
  constexpr const char *kIdentifier = "desktopfs:44415441-0000-4000-8000-000000000001";
  constexpr unsigned kVolumesLookedAt = 8;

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

  std::vector<std::string> names;
  auto request = fileSystem.snapshotsRequest();
  request.setSource(source.c_str());
  auto answer = co_await request.send();
  if (answer.ok()) {
    for (auto name : answer.results().getNames()) {
      names.push_back(name.cStr());
    }
  }

  for (const auto &stale : names) {
    auto forget = fileSystem.forgetRequest();
    forget.setSource(source.c_str());
    forget.setName(stale.c_str());
    failures += !(co_await forget.send()).ok();
  }

  if (keep) {
    auto taken = fileSystem.snapshotRequest();
    taken.setSource(source.c_str());
    taken.setName(keep);
    failures += !(co_await taken.send()).ok();
  }

  executor.stop();
  co_return;
}

static int resetSnapshots(const char *keep) {
  desktop::base::Channel channel;
  if (openService("filesystem.desktopfs", channel) != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::FileSystem::kInterfaceId);
  desktop::rpc::FileSystem::Client fileSystem(transport);
  transport.start();
  executor.spawn(resetSnapshots(executor, fileSystem, keep, failures));
  executor.run();
  transport.close();
  return failures;
}

// Commits a file, so that statvfs, which reports the committed state, includes it.
static int commitFile(const std::string &path) {
  auto descriptor = open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    return errno;
  }
  auto error = fsync(descriptor) ? errno : 0;
  close(descriptor);
  return error;
}

static uint64_t freeBytes(const std::string &path) {
  struct statvfs space = {};
  if (statvfs(path.c_str(), &space)) {
    return 0;
  }
  return static_cast<uint64_t>(space.f_bavail) * space.f_frsize;
}

// The inode a file created at `path` gets, which on desktopfs is the lowest free object number.
// The file is removed again, so that number is free once more. Zero if it could not be created.
static ino_t numberCreatedAt(const std::string &path) {
  auto descriptor = open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
  if (descriptor < 0) {
    return 0;
  }

  struct stat described = {};
  auto number = fstat(descriptor, &described) ? 0 : described.st_ino;
  close(descriptor);
  unlink(path.c_str());
  return number;
}

// Writes to a new file on a nearly full volume until write() fails, which must be with ENOSPC
// rather than a fault in the store that needed the space. That the process is still running
// afterwards is part of the test.
//
// Then creates a file and a directory on the full volume. Refused partway, a create must leave
// nothing behind: its number is free again, so once there is room the next create takes it.
static int writeUntilFull(const std::string &path, const char *label) {
  constexpr size_t kChunk = 64 * 1024;

  auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (descriptor < 0) {
    debugf("  %s: open said errno %d.\n", label, errno);
    return 1;
  }

  const auto probe = path + "-probe";
  auto number = numberCreatedAt(probe);

  // Bounded by what was free, with room to spare, so a volume that never says it is full ends the
  // loop rather than hanging the suite.
  auto limit = freeBytes(path.substr(0, path.rfind('/'))) + 16 * kChunk;
  std::vector<unsigned char> buffer(kChunk, 0x5a);
  uint64_t written = 0;
  auto error = 0;
  auto failures = 0;
  while (written <= limit) {
    auto moved = write(descriptor, buffer.data(), buffer.size());
    if (moved < 0) {
      error = errno;
      break;
    }
    if (moved != static_cast<ssize_t>(buffer.size())) {
      debugf("  %s: a write moved %zd bytes.\n", label, moved);
      ++failures;
      break;
    }
    written += kChunk;
  }

  if (error != ENOSPC) {
    debugf("  %s: after %llu bytes, write said errno %d.\n", label,
           static_cast<unsigned long long>(written), error);
    ++failures;
  }

  // The refused write left the length where the last accepted one put it.
  struct stat described = {};
  if (fstat(descriptor, &described) || (static_cast<uint64_t>(described.st_size) != written)) {
    debugf("  %s: the file is %lld bytes long, not %llu.\n", label,
           static_cast<long long>(described.st_size), static_cast<unsigned long long>(written));
    ++failures;
  }

  auto refused = 0;
  if (auto created = open(probe.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644); created >= 0) {
    close(created);
    unlink(probe.c_str());
  } else {
    ++refused;
  }

  if (mkdir(probe.c_str(), 0755) == 0) {
    rmdir(probe.c_str());
  } else {
    ++refused;
  }

  // Room again, without freeing a number as removing a file would.
  failures += (ftruncate(descriptor, 0) != 0) || (fsync(descriptor) != 0);
  if (refused) {
    auto again = numberCreatedAt(probe);
    if (!number || (again != number)) {
      debugf("  %s: a create after %d refused one(s) took number %llu, not %llu.\n", label, refused,
             static_cast<unsigned long long>(again), static_cast<unsigned long long>(number));
      ++failures;
    }
  } else {
    debugf("  %s: the full volume refused no create, so none was checked.\n", label);
  }

  // What was accepted reaches the volume, in the space it was allocated.
  if (close(descriptor)) {
    debugf("  %s: close said errno %d.\n", label, errno);
    ++failures;
  }

  failures += unlink(path.c_str()) != 0;
  return failures;
}

// Writes the file overwriteOnAFullVolume overwrites, and commits it.
static int writeTarget(const std::string &target, size_t length, const char *label) {
  int failures = 0;
  if (auto error = writeLikeCp(target, length, 1)) {
    debugf("  %s: writing the file said errno %d.\n", label, error);
    ++failures;
  }
  failures += commitFile(target) != 0;
  return failures;
}

// Overwriting a file on a volume with less free space than the file holds. The new contents fit
// only in the blocks the truncation freed, which a commit has to release first. Then writing a new
// file until the volume is full, and deleting it.
static int overwriteOnAFullVolume(const std::string &directory, const std::string &target,
                                  size_t length, const char *label) {
  int failures = 0;
  if (freeBytes(directory) >= length) {
    debugf("  %s: %llu bytes are still free.\n", label,
           static_cast<unsigned long long>(freeBytes(directory)));
    ++failures;
  }

  // More than once, since each overwrite frees what the one before it wrote.
  for (unsigned seed = 3; seed <= 4; ++seed) {
    if (auto error = writeLikeCp(target, length, seed)) {
      debugf("  %s: overwriting the file said errno %d.\n", label, error);
      ++failures;
    } else if (!holdsPattern(target, length, seed)) {
      debugf("  %s: the file does not read back.\n", label);
      ++failures;
    }
    failures += commitFile(target) != 0;
  }

  // Then the rest of the volume.
  failures += writeUntilFull(directory + "/overflow", label);
  return failures;
}

// Whether the device under the build's data volume accepts discards, asked through the partition
// the volume is mounted from: 1 or 0, or -1 if it could not be asked.
static desktop::base::Task askDataDiscards(desktop::base::Executor &executor, int &answer) {
  desktop::base::Channel volumes;
  if (openService("volumes", volumes) != desktop::SystemCallError::kSuccess) {
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client volumesTransport(executor, std::move(volumes),
                                              desktop::rpc::VolumeRegistry::kInterfaceId);
  desktop::rpc::VolumeRegistry::Client registry(volumesTransport);
  volumesTransport.start();

  auto openRequest = registry.openRequest();
  openRequest.setName(testDataSource.c_str());
  auto opened = co_await openRequest.send();
  if (opened.ok()) {
    desktop::base::rpc::Client blockTransport(executor, opened.handles.volume.take(),
                                              desktop::rpc::Block::kInterfaceId);
    desktop::rpc::Block::Client block(blockTransport);
    blockTransport.start();

    auto described = co_await block.infoRequest().send();
    if (described.ok()) {
      answer = described.results().getDiscards() ? 1 : 0;
    }
    blockTransport.close();
  }

  volumesTransport.close();
  executor.stop();
}

// A removed file's blocks reach the device as discards. The commit that frees them comes on the
// writeback timer, and the discard pass after it, so the volume's count of discarded blocks grows
// by at least the file within a few of its five-second intervals. Whether the device acts on them
// is not visible here; under QEMU, Data.img gives the space back to the host.
static int discardsFreedBlocks() {
  debugf("Discarding a removed file's blocks:\n");

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  auto discards = -1;
  executor.spawn(askDataDiscards(executor, discards));
  executor.run();
  if (discards < 0) {
    debugf("  asking the data volume's device whether it discards failed.\n");
    return 1;
  }

  if (!discards) {
    printf("  The data volume's device does not discard.\n");
    return 0;
  }

  const std::string path = onTestData("/discarded");
  constexpr size_t kLength = 4 * 1024 * 1024;
  unlink(path.c_str());
  if (auto error = writeLikeCp(path, kLength, 5)) {
    debugf("  writing the file said errno %d.\n", error);
    unlink(path.c_str());
    return 1;
  }

  desktop::stats::Space before;
  if (!desktop::stats::readSpace(testDataRoot.c_str(), before) || !before.blockSize) {
    debugf("  reading %s's space failed.\n", testDataRoot.c_str());
    unlink(path.c_str());
    return 1;
  }

  if (unlink(path.c_str())) {
    debugf("  removing the file said errno %d.\n", errno);
    return 1;
  }

  auto wanted = kLength / before.blockSize;
  desktop::stats::Space after;
  for (int tries = 0; tries < 120; ++tries) {
    if (desktop::stats::readSpace(testDataRoot.c_str(), after) &&
        (after.discardedBlocks - before.discardedBlocks >= wanted)) {
      return 0;
    }

    timespec pause{0, 250 * 1000 * 1000};
    nanosleep(&pause, nullptr);
  }

  debugf("  %llu blocks were discarded in 30 seconds after removing a file of %llu.\n",
         static_cast<unsigned long long>(after.discardedBlocks - before.discardedBlocks),
         static_cast<unsigned long long>(wanted));
  return 1;
}

static int overwritesOnAFullVolume() {
  debugf("Overwriting a file on a nearly full volume, then filling it:\n");

  const std::string directory = onTestData("/full");
  const std::string target = directory + "/target";
  const std::string filler = directory + "/filler";
  constexpr size_t kLength = 800 * 1024;

  // With nothing kept, freed blocks are released by the next commit. With a snapshot, by a sweep.
  auto failures = resetSnapshots(nullptr);

  unlink(target.c_str());
  unlink(filler.c_str());
  unlink((directory + "/overflow").c_str());
  rmdir(directory.c_str());
  if (mkdir(directory.c_str(), 0755)) {
    debugf("  mkdir said errno %d.\n", errno);
    return failures + 1;
  }

  failures += writeTarget(target, kLength, "with no snapshot");

  // Everything but half the file's size, less room for the filler's own trees: the committed one,
  // and the next, which the volume keeps space for. A write past what fits fails with ENOSPC, so
  // the fill must stop short of it. Filling the volume is most of this test's time, so both
  // passes share the filler.
  auto free = freeBytes(directory);
  auto trees = 2 * free / 255;
  if (free <= kLength / 2 + trees) {
    debugf("  only %llu bytes are free.\n", static_cast<unsigned long long>(free));
    ++failures;
  } else if (auto error = fillFile(filler, static_cast<size_t>(free - kLength / 2 - trees))) {
    debugf("  filling the volume said errno %d.\n", error);
    ++failures;
  }
  failures += commitFile(filler) != 0;

  failures += overwriteOnAFullVolume(directory, target, kLength, "with no snapshot");

  // The snapshot holds the filler, which stays anyway, but not the target, whose overwrites must
  // be able to reuse what they free. So the target is deleted and committed before the snapshot is
  // taken, and written again after it.
  failures += unlink(target.c_str()) != 0;
  failures += commitFile(filler) != 0;
  failures += resetSnapshots("full-volume");
  failures += writeTarget(target, kLength, "with a snapshot");
  failures += overwriteOnAFullVolume(directory, target, kLength, "with a snapshot");

  failures += unlink(filler.c_str()) != 0;
  failures += unlink(target.c_str()) != 0;
  failures += rmdir(directory.c_str()) != 0;

  // Left as useSnapshots leaves it, which its next run depends on.
  failures += resetSnapshots("kept-across-boots");
  return failures;
}

// The descriptor table, including descriptors 0, 1 and 2.
//
// Shell redirection is built on this, and it is checked here rather than through the shell so a
// failure says which half broke. Everything below changes this program's own standard output, so
// the originals are saved first and restored last, and nothing in between may printf, since
// descriptor 1 is mostly a file.
static int usePosixDescriptors() {
  debugf("Redirecting this program's own descriptors:\n");

  const std::string directory = onTestData("/descriptors");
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

  // Flush stdio before the descriptor under it moves.
  fflush(nullptr);

  // Where a shell saves the original while a command runs: above 9, so a redirection naming a
  // single digit cannot collide with it.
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
    // The file is now at 1 and the descriptor it was opened on is closed, as zsh's redup() does
    // after placing the copy.
    close(file);

    // Merging, as 2>&1 does: one description under two numbers, sharing a position so neither
    // overwrites the other.
    failures += dup2(1, 2) != 2;

    failures += write(1, kFirst, strlen(kFirst)) != static_cast<ssize_t>(strlen(kFirst));
    failures += write(2, kSecond, strlen(kSecond)) != static_cast<ssize_t>(strlen(kSecond));

    auto terminalDuring = isatty(1);

    // Closing one of the three and opening again, the other form of redirection, which checks that
    // the free-descriptor search starts at zero.
    failures += close(1) != 0;
    auto reopened = open(second.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (reopened != 1) {
      debugf("  open after close(1) answered %d rather than 1, errno %d.\n", reopened, errno);
      failures += 1;
    }
    if (reopened >= 0) {
      close(reopened);
    }

    // Restore, as zsh's fixfds() does: the terminal is back on descriptor 1.
    failures += dup2(savedOut, 1) != 1;
    failures += dup2(savedError, 2) != 2;
    auto terminalAfter = isatty(1);

    debugf("  descriptor 1 is a terminal before, during and after: %s, %s, %s.\n",
           terminalBefore ? "yes" : "no", terminalDuring ? "yes" : "no",
           terminalAfter ? "yes" : "no");
    failures += !terminalBefore || terminalDuring || !terminalAfter;

    // What the two descriptors wrote, in order and with nothing overwritten.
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

  // A closed descriptor is bad, whatever its number.
  auto spare = open(path.c_str(), O_RDONLY);
  failures += spare < 0;
  if (spare >= 0) {
    failures += close(spare) != 0;
    errno = 0;
    failures += (close(spare) != -1) || (errno != EBADF);
    errno = 0;
    failures += (dup2(spare, 5) != -1) || (errno != EBADF);
  }

  // The table does not grow to whatever number a caller asks for.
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
  // '\n' rather than std::endl: cout is synced with stdio by default, so this goes to the same
  // buffer as the printf below and stays in order without a flush.
  std::cout << '\n';

  // A caught reference names the thrown type rather than the catching type, which requires each
  // typeinfo to be unique.
  const std::exception &thrown = SortAbandoned("");
  debugf("typeid sees through the base reference: %s.\n",
         typeid(thrown) == typeid(SortAbandoned) ? "yes" : "no");

  // The compiler lowers complex multiplication to a call to compiler-rt's __muldc3, which neither
  // the C nor the C++ library supplies. The operands are volatile so the call is made at run time
  // rather than folded at -O3.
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

// Exercises futexes: the value check that closes the window between losing a compare-and-exchange
// and parking, and the parking itself.
//
// Ports signal that something named by a handle is ready; a futex lets one thread wait for another
// to release a word, with no handle and no allocation.
//
// Nothing here is woken by another thread. This checks the value check, the timeout and the wait
// that deschedules; useThreads covers a cross-thread wake through a contended mutex.
static int useFutexes() {
  int word = 1;

  // A word that has already changed ends the wait at once. This is why the value is passed in:
  // between losing the exchange and arriving here, the holder may have released the word and woken
  // a queue this thread had not joined yet. kNotReady is EAGAIN, 11.
  debugf("Parking on a word that changed: %ld.\n",
         static_cast<long>(desktop::base::futexWait(&word, 2, desktop::kDeadlineNever)));

  // Matching, but with a deadline already passed, which checks rather than waits.
  debugf("Parking with no time to wait: %ld.\n",
         static_cast<long>(desktop::base::futexWait(&word, 1, 0)));

  // Matching, with a deadline. Nothing will wake it, so it returns kTimedOut at the deadline and
  // not before: the deadline is the time the call ends, however the wait got there. Spurious
  // wakeups are allowed, so one waits again for the same deadline.
  auto deadline = desktop::base::deadlineAfter(std::chrono::microseconds(50000));
  auto parked = desktop::SystemCallError::kSuccess;
  while (parked == desktop::SystemCallError::kSuccess) {
    parked = desktop::base::futexWait(&word, 1, desktop::base::systemDeadline(deadline));
  }
  auto early = desktop::base::MonotonicClock::now() < deadline;
  debugf("Parking until a deadline 50000 microseconds away: %ld.\n", static_cast<long>(parked));
  if ((parked != desktop::SystemCallError::kTimedOut) || early) {
    desktop::base::logError("A futex deadline ended with %ld%s.", static_cast<long>(parked),
                            early ? " before the deadline" : "");
    return 1;
  }

  // Waking a word nobody waits on. The waker holds the lock, not the waiters, so zero woken is a
  // normal answer.
  debugf("Waking a word nobody is on: %ld.\n",
         static_cast<long>(desktop::base::futexWake(&word, 1)));

  // A word straddling two pages has two physical addresses, so the address must be aligned. kFault
  // is EFAULT, 14.
  auto *misaligned = reinterpret_cast<int *>(reinterpret_cast<char *>(&word) + 1);
  debugf("Parking on an unaligned word: %ld.\n",
         static_cast<long>(desktop::base::futexWait(misaligned, 0, 0)));

  return 0;
}

// Races wakes against timeouts: several threads park on one word with deadlines of a few
// microseconds while another wakes the word as fast as it can, so a waker often takes a waiter
// whose timeout has just expired. The waker signals after releasing the queue's lock, and by then
// that waiter may have returned and its frame gone, so the kernel must not touch it again. The same
// race reaches the timer each thread waits with: a waiter woken while its timer is expiring arms
// that timer for its next wait, which the old expiry must not signal. A failure here is mostly a
// panic or a hang; the checks are that every wait ends as a wake or a timeout, and that a timeout
// never comes before its deadline.
static int useFutexWakeTimeoutRace() {
  constexpr int kWaiters = 4;
  constexpr int kRounds = 2000;

  std::atomic<int> word = 0;
  std::atomic<bool> stop = false;
  std::atomic<int> failures = 0;
  std::atomic<long> woken = 0;
  std::atomic<long> timedOut = 0;

  // Alternates waking one with waking all: one takes a single waiter at a time, while all takes a
  // batch and signals each in turn, which leaves the later ones taken but not yet signalled the
  // longest.
  std::thread waker([&] {
    for (size_t wakes = 0; !stop.load(std::memory_order_relaxed); ++wakes) {
      desktop::base::futexWake(reinterpret_cast<int *>(&word), (wakes & 1) ? 1 : SIZE_MAX);
    }
  });

  std::vector<std::thread> waiters;
  for (int i = 0; i < kWaiters; ++i) {
    waiters.emplace_back([&, i] {
      for (int round = 0; round < kRounds; ++round) {
        auto deadline =
            desktop::base::deadlineAfter(std::chrono::microseconds((round + i * 7) % 61));
        auto parked = desktop::base::futexWait(reinterpret_cast<int *>(&word), 0,
                                               desktop::base::systemDeadline(deadline));
        auto ended = desktop::base::MonotonicClock::now();
        if (parked == desktop::SystemCallError::kSuccess) {
          ++woken;
        } else if ((parked == desktop::SystemCallError::kTimedOut) && (ended >= deadline)) {
          ++timedOut;
        } else {
          // Signed, since a wait that ended some other way may have ended after its deadline.
          desktop::base::logError("A raced futex wait ended with %ld, %lld ns before its deadline.",
                                  static_cast<long>(parked),
                                  static_cast<long long>((deadline - ended).count()));
          ++failures;
        }
      }
    });
  }

  for (auto &waiter : waiters) {
    waiter.join();
  }

  stop = true;
  waker.join();

  debugf("Racing futex wakes against timeouts: %s.\n", failures ? "failed" : "passed");
  desktop::base::logDebug("%ld raced futex waits were woken and %ld timed out.", woken.load(),
                          timedOut.load());
  return failures;
}

// A Linux extension that mlibc declares only under _GNU_SOURCE, which the C library is compiled
// with and programs are not. Declared here rather than enabling _GNU_SOURCE for programs, which
// would expose more than the POSIX surface.
extern "C" pid_t gettid(void);

namespace {

// The worker's return value, so pthread_join is checked for the value it carries and not only for
// returning.
constexpr long kWorkerResult = 0x5eed;

constexpr int kWorkers = 4;
constexpr int kIncrements = 10000;

// Incremented by every worker under one mutex. A lost update means the mutex admitted two threads,
// and the count is large enough that four threads on four processors actually collide.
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

// Destroyed when a thread exits rather than at process exit, which shows the C++ runtime's
// per-thread teardown ran: mlibc registers it through __cxa_thread_atexit_impl and calls it from
// thread_exit, after the thread function returns.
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

  // Touched so it is constructed, which registers the destructor.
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
  // Distinct identifiers matter: mlibc's mutexes record the owner's identifier, so two threads with
  // the same number would each appear to own the other's locks. The main thread's comes from the
  // same kernel counter as every other, rather than the constant mlibc falls back to without a
  // sysdep.
  debugf("The main thread is %d.\n", gettid());

  // mlibc's default guard is one page. A smaller request is rounded up by PrepareStack, while zero
  // opts out; both threads running shows the guarded and unguarded paths each leave a usable stack
  // above their guard.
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

  // Waited for under the mutex, as a condition variable must be: the predicate check and the wait
  // must be one step, or the signal can land between them and be missed.
  pthread_mutex_lock(&handshake.mutex);
  while (!handshake.arrived) {
    pthread_cond_wait(&handshake.ready, &handshake.mutex);
  }
  auto announced = handshake.id;
  pthread_mutex_unlock(&handshake.mutex);

  debugf("A second thread reported itself as %d, and it is %s the main thread.\n", announced,
         (announced == gettid()) ? "somehow" : "not");

  pthread_join(announcer, nullptr);

  // Four threads and one lock, on four processors. The count shows the lock held; reaching this
  // line shows the futex woke a thread on another thread's behalf.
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

  // A detached thread is never joined and cleans up after itself, so the handshake shows it ran.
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

  // The same through libc++, as programs usually write it. std::thread is pthread_create and
  // std::mutex a pthread mutex, so this checks the layer above.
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

  // A timed condition wait with nothing to wake it times out at its deadline, not before, in the
  // default clock and in the monotonic one a condition can be given, as Mesa's are.
  auto failures = 0;
  for (auto clock : {CLOCK_REALTIME, CLOCK_MONOTONIC}) {
    pthread_condattr_t attributes;
    pthread_condattr_init(&attributes);
    pthread_condattr_setclock(&attributes, clock);
    pthread_cond_t condition;
    pthread_cond_init(&condition, &attributes);
    pthread_condattr_destroy(&attributes);
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

    constexpr long kWait = 50'000'000; // Nanoseconds.
    struct timespec deadline = {};
    clock_gettime(clock, &deadline);
    deadline.tv_nsec += kWait;
    if (deadline.tv_nsec >= 1'000'000'000) {
      deadline.tv_nsec -= 1'000'000'000;
      ++deadline.tv_sec;
    }
    auto started = std::chrono::steady_clock::now();
    pthread_mutex_lock(&mutex);
    auto result = pthread_cond_timedwait(&condition, &mutex, &deadline);
    pthread_mutex_unlock(&mutex);
    auto waited = std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - started)
                      .count();
    pthread_cond_destroy(&condition);

    const char *name = (clock == CLOCK_MONOTONIC) ? "monotonic" : "realtime";
    if (result != ETIMEDOUT || waited < kWait / 1000) {
      debugf("  a %s timed wait of 50 ms returned %d after %lld us.\n", name, result,
             static_cast<long long>(waited));
      ++failures;
    } else {
      debugf("  a %s timed wait of 50 ms timed out after %lld us.\n", name,
             static_cast<long long>(waited));
    }
  }
  return failures;
}

// Exercises timers: rearming one, what a deadline delivers to a port, and that a timer fires once
// rather than being a level.
//
// A timer plus a port gives a program sleeps and deadlines on anything it waits for. Nothing else
// in the interface waits for time to pass.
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

  // Arming one that is already armed, as a program does each time it sets a new deadline. Both
  // calls succeed.
  debugf("Arming a timer twice: %ld, %ld.\n",
         static_cast<long>(
             desktop::base::timerSet(timer,
                                     desktop::base::systemDeadline(desktop::base::deadlineAfter(
                                         std::chrono::microseconds(1000000))),
                                     0)),
         static_cast<long>(
             desktop::base::timerSet(timer,
                                     desktop::base::systemDeadline(desktop::base::deadlineAfter(
                                         std::chrono::microseconds(50000))),
                                     5000000)));

  // Cancelling, then finding nothing left to cancel. A deadline can be withdrawn until it passes,
  // which lets a timer serve as the timeout on something that finished in time. kAlready is
  // EALREADY, 114.
  debugf("Cancelling it: %ld. Again: %ld.\n", static_cast<long>(desktop::base::timerCancel(timer)),
         static_cast<long>(desktop::base::timerCancel(timer)));

  // Bound first and armed second: arming leaves the timer unsignalled, so a binding made before it
  // reports this deadline rather than the last one.
  debugf("Binding it to a port: %ld.\n",
         static_cast<long>(desktop::base::objectWaitAsync(timer, port, 0x77, desktop::kSignalReady,
                                                          desktop::kWaitOnce)));

  timespec before;
  timespec after;
  clock_gettime(CLOCK_MONOTONIC, &before);

  error = desktop::base::timerSet(
      timer,
      desktop::base::systemDeadline(desktop::base::deadlineAfter(std::chrono::microseconds(50000))),
      5000000);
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

  // A timer stays signalled once it fires, and the binding was one-shot, so it has delivered its
  // one packet. There is no second packet: a deadline is not a queue.
  debugf("Anything more from it: %ld.\n", static_cast<long>(waitOne(port, fired, 0)));

  // A sub-millisecond deadline, which the interface promises to honor. This checks it is not
  // answered early: the hardware count is scaled from a calibrated cycles-per-millisecond figure
  // and can be slightly short, and a timer interrupt that fires before the deadline must rearm
  // rather than signal. The actual duration is logged rather than bounded above, since the latency
  // after the interrupt (deferred call, wake, switch) varies by machine and a ceiling would be
  // flaky.
  //
  // A separate timer, since the one above has fired and is still signalled: binding a signalled
  // object queues a packet immediately, and a later arming that unsignals it does not remove that
  // packet, so the wait would return at once.
  constexpr int64_t kShortDeadline = 500;
  int failures = 0;

  desktop::TimerHandle shortTimer;
  if (auto made = desktop::base::timerCreate(&shortTimer);
      made != desktop::SystemCallError::kSuccess) {
    debugf("Creating a timer for a short deadline failed with %ld.\n", static_cast<long>(made));
    return 1;
  }

  if (auto bound = desktop::base::objectWaitAsync(shortTimer, port, 0x78, desktop::kSignalReady,
                                                  desktop::kWaitOnce);
      bound != desktop::SystemCallError::kSuccess) {
    debugf("Binding a short deadline failed with %ld.\n", static_cast<long>(bound));
    return 1;
  }

  clock_gettime(CLOCK_MONOTONIC, &before);
  error = desktop::base::timerSet(shortTimer,
                                  desktop::base::systemDeadline(desktop::base::deadlineAfter(
                                      std::chrono::microseconds(kShortDeadline))),
                                  0);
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

// A binding kept across reads must report every message, however a write lines up with a read that
// finds nothing. When channels counted messages, an empty read took the count with a zero-timeout
// wait and gave it back, and a write landing between the two went to the departed waiter, told no
// watcher, and left its message unread with nothing to report it. A binding made per wait hid that,
// since making one reports a message already waiting.
//
// Statistical, since the window is a few instructions: the writer sends each message as soon as the
// reader has taken the last, so the reader's empty read and the next write overlap. A lost report
// shows as a wait that times out with a message queued.
static int raceEmptyReads() {
  constexpr int kMessages = 3000;
  constexpr int64_t kPatience = 2000000;

  desktop::PortHandle port;
  desktop::ChannelHandle reading;
  desktop::ChannelHandle writing;
  auto error = desktop::base::portCreate(&port);
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::channelCreate(&reading, &writing);
  }
  if (error == desktop::SystemCallError::kSuccess) {
    error = desktop::base::objectWaitAsync(reading, port, 1, desktop::kSignalReady, 0);
  }
  if (error != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Setting up the empty-read race failed with %ld.",
                            static_cast<long>(error));
    return 1;
  }

  std::atomic<int> taken = 0;
  std::atomic<bool> stopping = false;
  std::thread writer([&] {
    for (int sent = 0; sent < kMessages; ++sent) {
      while ((taken.load(std::memory_order_acquire) < sent) &&
             !stopping.load(std::memory_order_relaxed)) {
        desktop::base::threadYield();
      }
      if (stopping.load(std::memory_order_relaxed)) {
        return;
      }
      (void)desktop::base::channelWrite(writing, &sent, sizeof(sent), nullptr, 0);
    }
  });

  int failures = 0;
  int received = 0;
  while (received < kMessages) {
    desktop::PortPacket packet{};
    auto waited = waitOne(port, packet, kPatience);

    for (;;) {
      int value = 0;
      size_t size = sizeof(value);
      size_t handles = 0;
      if (desktop::base::channelRead(reading, &value, &size, nullptr, &handles) !=
          desktop::SystemCallError::kSuccess) {
        break;
      }

      if (waited != desktop::SystemCallError::kSuccess) {
        desktop::base::logError("Message %d of %d was queued with nothing reporting it.", received,
                                kMessages);
        ++failures;
      }

      ++received;
      taken.store(received, std::memory_order_release);
    }

    if (failures || (waited != desktop::SystemCallError::kSuccess)) {
      break;
    }
  }

  if (!failures && (received != kMessages)) {
    desktop::base::logError("The empty-read race received %d of %d messages.", received, kMessages);
    ++failures;
  }

  stopping.store(true, std::memory_order_relaxed);
  writer.join();

  desktop::base::handleClose(writing);
  desktop::base::handleClose(reading);
  desktop::base::handleClose(port);
  return failures;
}

// Exercises bindings: a source reporting to a port instead of being polled, how a level binding
// keeps reporting, what closing a bound handle reports, and two ports bound to each other, which
// constrains how signalling is built.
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

  // A level binding on a channel's kSignalReady keeps reporting while messages remain, with no
  // rearming.
  debugf("Binding a channel to a port: %ld.\n", static_cast<long>(desktop::base::objectWaitAsync(
                                                    first, port, 0x11, desktop::kSignalReady, 0)));

  for (int i = 0; i < 3; ++i) {
    char message = static_cast<char>('a' + i);
    error = desktop::base::channelWrite(second, &message, sizeof(message), nullptr, 0);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("channelWrite failed with %ld.\n", static_cast<long>(error));
      return 1;
    }
  }

  // Read until the channel is empty, with a report for each round that finds more. The count in a
  // packet is a hint, so the loop trusts the read rather than the number; the extra round a level
  // costs is the packet that says to look once more.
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

  // Closing the handle a binding was made through ends the binding, and it reports that last.
  // Without this, a waiter expecting a packet for this key would wait forever. kCanceled is
  // ECANCELED, 125.
  debugf("Closing the bound handle: %ld.\n", static_cast<long>(desktop::base::handleClose(first)));

  desktop::PortPacket farewell{};
  auto took = waitOne(port, farewell, 0);
  debugf("What it left behind: %ld, status %ld, key %llu. Anything more: %ld.\n",
         static_cast<long>(took), static_cast<long>(farewell.status),
         static_cast<unsigned long long>(farewell.key),
         static_cast<long>(waitOne(port, farewell, 0)));

  // Removing a binding before it reports. The port is empty and nothing is bound to it, so the
  // binding made here has never fired.
  desktop::PortHandle quiet;
  if (desktop::base::portCreate(&quiet) == desktop::SystemCallError::kSuccess) {
    debugf("Binding then cancelling: %ld, %ld. Cancelling again: %ld.\n",
           static_cast<long>(
               desktop::base::objectWaitAsync(second, quiet, 0x22, desktop::kSignalReady, 0)),
           static_cast<long>(desktop::base::objectWaitCancel(second, quiet, 0x22)),
           static_cast<long>(desktop::base::objectWaitCancel(second, quiet, 0x22)));

    desktop::base::handleClose(quiet);
  }

  // Two ports, each bound to the other. A port is an object like any other, so delivering to one
  // signals a port with its own binding. If delivery happened where the signal did, the two locks
  // would be taken inside each other in both orders.
  //
  // Sending to one starts it. The number of packets is bounded, since a packet already in flight is
  // not sent twice; the check is that this returns.
  desktop::PortHandle left;
  desktop::PortHandle right;
  if ((desktop::base::portCreate(&left) == desktop::SystemCallError::kSuccess) &&
      (desktop::base::portCreate(&right) == desktop::SystemCallError::kSuccess)) {
    desktop::base::objectWaitAsync(left, right, 0xaa, desktop::kSignalReady, 0);
    desktop::base::objectWaitAsync(right, left, 0xbb, desktop::kSignalReady, 0);

    desktop::PortPacket packet{};
    packet.key = 0x99;
    packet.type = desktop::PortPacket::Type::kUser;
    debugf("Ports bound to each other -- sending: %ld.\n",
           static_cast<long>(desktop::base::portSend(left, &packet)));

    // Bounded because each port stays ready while the other holds a packet: taking one from the
    // left rearms the binding reporting the right, which is still not empty, so it reports again.
    // That is a level behaving as specified, not a kernel loop; the check is that the call returns.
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

// Waits for a process to end and returns its exit code.
//
// No single call does both: a binding reports that the process has ended, like anything else that
// becomes signalled, and the code is read afterwards.
static desktop::SystemCallError waitForProcess(desktop::ProcessHandle process, long *code,
                                               int64_t timeout) {
  desktop::PortHandle port;
  auto error = desktop::base::portCreate(&port);
  if (error != desktop::SystemCallError::kSuccess) {
    return error;
  }

  // An ended process is already signalled, so the binding delivers at once and a zero timeout finds
  // it.
  error =
      desktop::base::objectWaitAsync(process, port, 0, desktop::kSignalReady, desktop::kWaitOnce);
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

  // The kernel refuses an entry point or stack outside user space, so a bad value never reaches an
  // iretq that would fault with a kernel code segment.
  desktop::ThreadHandle rejected;
  error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0xffffffff80000000),
                                      reinterpret_cast<void *>(0x20000), nullptr, &rejected);
  debugf("Creating a thread outside user space: %ld.\n", static_cast<long>(error));

  // A process handle without kControl names the process but gives no way into it, and a thread
  // handle without kStart names a thread its holder cannot run. The second lets a program prepare a
  // thread and hand out a handle that cannot start it.
  //
  // The two kTransfer constants below are the same bit spelled with different enumerations, since
  // the handles are of different kinds. The kernel checks rights against the kind of object a
  // handle names.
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

  // Starting it twice fails the state check rather than making a second thread.
  debugf("Starting it again: %ld.\n", static_cast<long>(desktop::base::threadStart(thread)));

  debugf("Closing the child's handles: %ld, %ld, %ld.\n",
         static_cast<long>(desktop::base::handleClose(thread)),
         static_cast<long>(desktop::base::handleClose(process)),
         static_cast<long>(desktop::base::handleClose(addressSpace)));

  // Create and close enough processes to reuse the slots the three above released. A handle is a
  // slot and a generation, and the generation makes a stale handle name nothing rather than
  // whatever reused the slot, so the result should be the same low bits with a higher generation.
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

// Exercises process teardown: the exit code, what happens to the threads it still had, and how long
// its record lasts.
//
// One thread starts at an unmapped address and faults. The fault must end the whole process,
// including the suspended threads, without the Loader constructing an image.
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

  // Create them all before any runs. A started thread faults as soon as it is scheduled, ending the
  // process, and an ending process accepts no new threads, so creating and starting in one pass
  // would race the first thread.
  desktop::ThreadHandle threads[kThreads];
  for (int i = 0; i < kThreads; ++i) {
    error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                        reinterpret_cast<void *>(0x20000), nullptr, &threads[i]);
    if (error != desktop::SystemCallError::kSuccess) {
      debugf("threadCreate failed on thread %d with %ld.\n", i, static_cast<long>(error));
      return 1;
    }
  }

  // One runs. The other three never do: they are terminated because it faulted. A ready thread and
  // a never-started thread are collected by paths a thread ending itself does not reach.
  error = desktop::base::threadStart(threads[0]);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("threadStart failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  debugf("Created %d threads in a child and started one of them.\n", kThreads);

  // The wait blocks, since none of those threads has run yet. It is woken when the child ends: the
  // first fault in ring three ends the whole process, not one thread.
  long code = 0;
  error = waitForProcess(process, &code, -1);
  debugf("Waiting for it to end: %ld, exit code %ld.\n", static_cast<long>(error), code);

  // Already over, so this returns without blocking and reports the same code. The handle keeps the
  // answer available after the process itself is gone.
  long again = 0;
  debugf("Waiting again with no timeout at all: %ld, exit code %ld.\n",
         static_cast<long>(waitForProcess(process, &again, 0)), again);

  // Nothing more can be added to an ended process. The suspended threads were terminated with the
  // one that ran, so there is nothing to start, and a new thread has no process to join. Both are
  // kInvalid, 22.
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

// Exercises ending a process from outside, the same teardown reached from a caller that is not one
// of the threads being terminated.
static int terminateChildProcess() {
  const char name[] = "Victim";

  desktop::ProcessHandle process;
  desktop::AddressSpaceHandle space;
  auto error = desktop::base::processCreate(name, sizeof(name) - 1, nullptr, 0, &process, &space);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("processCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // Created and not started, so this process never executes an instruction. Ending it must still
  // collect the thread, which nothing else would.
  desktop::ThreadHandle thread;
  error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                      reinterpret_cast<void *>(0x20000), nullptr, &thread);
  if (error != desktop::SystemCallError::kSuccess) {
    debugf("threadCreate failed with %ld.\n", static_cast<long>(error));
    return 1;
  }

  // A handle that names the process but cannot stop it. Ending a process and adding a thread to it
  // are separate rights. kAccessDenied is 13.
  desktop::ProcessHandle inert;
  if (desktop::base::handleDuplicate(process, desktop::ProcessRights::kControl, &inert) ==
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

  // Terminating an already-ended process succeeds and does not change its exit code; the first
  // caller decides it.
  long unchanged = 0;
  desktop::base::processTerminate(process, 7);
  waitForProcess(process, &unchanged, 0);
  debugf("Terminating it again: its code is still %ld.\n", unchanged);

  desktop::base::handleClose(thread);
  debugf("Closing its handles: %ld, %ld.\n", static_cast<long>(desktop::base::handleClose(process)),
         static_cast<long>(desktop::base::handleClose(space)));

  return 0;
}

// Checks that an ended process holds nothing. Each turn builds a process with threads, ends it and
// waits for it, and the memory each turn uses (four kernel stack pages per thread, an address space
// and its tables) must be returned before the next turn.
//
// The loop afterwards is the check: half a gigabyte of pages allocated and touched, on a machine
// with less than that free, succeeds only if the processes released everything.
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

    // Create them all before any runs, as in exitChildProcess.
    desktop::ThreadHandle threads[kThreads];
    for (int i = 0; i < kThreads; ++i) {
      error = desktop::base::threadCreate(process, reinterpret_cast<void *>(0x10000),
                                          reinterpret_cast<void *>(0x20000), nullptr, &threads[i]);
      if (error != desktop::SystemCallError::kSuccess) {
        debugf("threadCreate failed on turn %d with %ld.\n", turn, static_cast<long>(error));
        return 1;
      }
    }

    // Half of the first process's threads are started and half never are, so both are covered.
    // Later turns leave every thread suspended: repeating a deliberate fatal page fault hundreds of
    // times only floods the kernel's diagnostics.
    if (!turn) {
      for (int i = 0; i < kThreads; i += 2) {
        desktop::base::threadStart(threads[i]);
      }
    }

    // Needed for a turn whose threads have not run yet. A process that already ended treats this as
    // success and keeps its exit code.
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

    auto error = desktop::base::pagesetCreate(kTurnPages * kPageSize, 0, &each);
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
    request.protection = desktop::MemoryPermissions::kReadWrite;
    request.cache = desktop::MemoryCache::kWriteBack;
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

// Exercises the object wrappers: the same system calls with the error code converted back into the
// exception the kernel reports, and handles owned by an object that closes them.
//
// Three things are checked. A failure arrives as the exception kernel/syscall/error.cpp maps it to,
// caught by its own type, which depends on typeinfo crossing out of libbase-cpp.so and breaks if
// those classes lose their Export. A wrapper closes its handle exactly once, shown by capturing a
// handle out of a scope and closing it again afterwards. And outcomes that are not failures
// (nothing to read yet, a wait that found nothing) return rather than throw.
static int useObjects() {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kPages = 16;

  int failures = 0;

  // What the scope below leaves behind, so closing it afterwards shows whether the destructor
  // already did.
  desktop::VmarHandle abandoned;

  try {
    auto vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kPages * kPageSize);
    abandoned = vmar.handle();

    debugf("Reserved %llu pages at %p, handle %llu, through the wrappers.\n",
           static_cast<unsigned long long>(vmar.size() / kPageSize),
           reinterpret_cast<void *>(vmar.start()),
           static_cast<unsigned long long>(static_cast<uint64_t>(vmar.handle())));

    // The address is returned rather than written through a pointer, unlike vmarAlloc.
    auto memory = reinterpret_cast<unsigned char *>(
        vmar.alloc(4 * kPageSize, desktop::MemoryPermissions::kReadWrite));
    strcpy(reinterpret_cast<char *>(memory), "Written through the wrapper.");
    debugf("Allocated %p, which says \"%s\".\n", static_cast<void *>(memory),
           reinterpret_cast<char *>(memory));

    // A pageset mapped in the same reservation, with protection and cache attributes as
    // enumerations rather than the longs the call carries.
    auto pageset = desktop::base::Pageset::create(2 * kPageSize);
    pageset.alloc(0, pageset.size());

    auto mapped = reinterpret_cast<unsigned char *>(
        vmar.map(pageset, pageset.size(), desktop::MemoryPermissions::kReadWrite));
    strcpy(reinterpret_cast<char *>(mapped), "Written through a mapping.");
    debugf("Mapped %llu bytes of pageset at %p, which says \"%s\".\n",
           static_cast<unsigned long long>(pageset.size()), static_cast<void *>(mapped),
           reinterpret_cast<char *>(mapped));

    // A second handle to the same reservation, which reports the same extent: both handles name one
    // object, so the wrapper's extra state comes with it.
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

    // Moving takes the handle and leaves the source empty, so the source's destructor closes
    // nothing and the reservation is released exactly once.
    auto duplicated = copy.handle();
    auto moved = std::move(copy);
    // Owned's move contract explicitly leaves the source empty and valid() only reads that handle.
    if (copy.valid() || // NOLINT(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
        !(moved.handle() == duplicated)) {
      debugf("Moving a wrapper left the source valid, or moved the wrong handle.\n");
      ++failures;
    }

    // Giving up ownership without closing, for a handle about to be passed to something that will
    // close it. The result must still name the reservation.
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

  // The scope has ended, so the destructor has run. kBadFile is EBADF, 9: the handle names nothing,
  // which shows it was closed exactly once.
  debugf("Closing the reservation the destructor already closed: %ld.\n",
         static_cast<long>(desktop::base::handleClose(abandoned)));

  // Each failure below is caught by its specific type rather than std::exception. A catch that fell
  // through to the base class would say nothing about which exception arrived or whose typeinfo it
  // was compared against.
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
    // The reverse: the code the call originally returned, which a catch site reports when it must
    // answer with an error code. ERANGE, 34.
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

  // check() on its own, over a call with no wrapper. A reserved handle holds no reference, so
  // closing it releases nothing.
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

  // Still running, so there is no exit code. tryExitCode reports that as an answer rather than a
  // failure.
  desktop::base::ProcessRef self(desktop::kCurrentProcess);
  long code = 0;
  if (self.tryExitCode(&code)) {
    debugf("This process reported an exit code of %ld while it was still running.\n", code);
    ++failures;
  } else {
    debugf("Asking this process for its exit code while it runs: not yet, and no exception.\n");
  }

  // The same pattern on a channel and a port: an empty source returns false rather than throwing,
  // so a caller can drain either in a loop.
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
  timer.setAfter(std::chrono::microseconds(60ull * 1000 * 1000));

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

// The interactive shell left running once the tests are done.
//
// No stream is given and nothing is captured: the Loader starts zsh in a Terminal window of its
// own, as the bar does. useZsh, by contrast, gives zsh its own channel so a script's output can be
// read back.
static desktop::base::Task shellLauncher(desktop::base::Executor &executor,
                                         desktop::rpc::Loader::Client &loader) {
  auto request = loader.launchRequest();
  request.setName("zsh");

  auto arguments = request.initArguments(1);
  arguments.set(0, "zsh");

  auto environment = request.initEnvironment(5);
  environment.set(0, "PATH=/Desktop/Apps");

  // The only shell here whose home is writable. /Home is the namespace's link to a directory on the
  // user volume, so .zshrc is read from there and history is kept there, which is why this shell's
  // settings survive a reboot; the scripted shells above keep HOME=/ and have none.
  environment.set(1, "HOME=/Home");

  // The terminal ports/zsh/termcap.c describes, which is what the terminal is. This enables zsh's
  // line editor; the scripted runs above use TERM=dumb, where zsh finds no terminal and reads lines
  // plainly, so their output is predictable.
  environment.set(2, "TERM=xterm-256color");
  environment.set(3, "PWD=/Home");
  environment.set(4, "COLORTERM=truecolor");
  request.setTerminal(true);

  auto launched = co_await request.send();
  if (!launched.ok()) {
    printf("The shell could not be started (%ld).\n", static_cast<long>(launched.status()));
    executor.stop();
    co_return;
  }

  desktop::base::Process child = launched.handles.process.take();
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
// tools/run.py sets it on every run, and it decides whether the machine stops itself or starts a
// shell.
static std::string endingRequested() { return bootOption("power", "none"); }

// Stops the machine through the power service, the last thing a headless run does.
//
// This is the only end-to-end check of the stop, and it cannot be an ordinary test case: it expects
// this process and everything else to stop existing, which nothing inside them can report.
// tools/run.py watches for the QMP event instead, prompted by the marker above. See
// services/power.md.
static desktop::base::Task stopCaller(desktop::base::Executor &executor,
                                      desktop::rpc::Power::Client &power, bool restarting) {
  if (restarting) {
    auto request = power.restartRequest();
    request.setReason("the test suite is finished");
    request.setReadyToStop(true);
    auto answered = co_await request.send();
    desktop::base::logError("Restart failed (%ld).", static_cast<long>(answered.status()));
  } else {
    auto request = power.shutdownRequest();
    request.setReason("the test suite is finished");
    request.setReadyToStop(true);
    auto answered = co_await request.send();
    desktop::base::logError("Shutdown failed (%ld).", static_cast<long>(answered.status()));
  }

  executor.stop();
}

static void stopMachine(bool restarting) {
  desktop::base::Channel channel;
  if (openService("power", channel) != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("The power service could not be reached, so nothing can stop.");
    return;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return;
  }

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Power::kInterfaceId);
  desktop::rpc::Power::Client power(transport);
  transport.start();
  executor.spawn(stopCaller(executor, power, restarting));
  executor.run();
  transport.close();
}

static void startShell() {
  printf("Starting a shell.\n");

  desktop::base::Channel channel;
  if (openService("loader", channel) != desktop::SystemCallError::kSuccess) {
    printf("The Loader could not be reached, so there is no shell to start.\n");
    return;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return;
  }

  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  transport.start();
  executor.spawn(shellLauncher(executor, loader));
  executor.run();
  transport.close();
}

// A program that allocates memory and never frees it, under a limit it sets on itself.
//
// Returning is the failure: it should run until the system ends it.
//
// The limit keeps this a test rather than a stress run. Without one, the child takes every page on
// the machine, and meanwhile every other process (DesktopFs, Volumes, the Compositor) is refused
// allocations on paths not all hardened for that, so a failure was as likely to be a service dying
// as a problem in the kill path. With a limit, the pages it is ended over are its own, the machine
// keeps its memory, and the fault arrives after a known number of pages.
//
// It sets the limit itself because a limit set from outside would race this loop.
//
// With `pagesets`, it touches the pages of a pageset it created instead of private memory, which
// are charged to it the same way, so a pageset is no way around the limit.
static int exhaustMemoryChild(bool pagesets) {
  constexpr size_t kPageSize = 0x1000;
  constexpr size_t kChunkPages = 512;
  constexpr int kAnonymous = MAP_PRIVATE | MAP_ANONYMOUS;

  // Well past what the image and stacks cost, so the limit is reached by pages it asked for, but
  // small enough to reach in a fraction of a second.
  constexpr uint64_t kLimitPages = 8192;

  uint64_t previous = 0;
  if (auto bounded = desktop::base::processSetLimit(
          desktop::kCurrentProcess, desktop::ProcessLimit::kPages, kLimitPages, &previous);
      bounded != desktop::SystemCallError::kSuccess) {
    return 4;
  }

  // Every process starts unlimited, so any other value means the limit was set by something else.
  if (previous) {
    return 5;
  }

  if (pagesets) {
    // Twice the limit, so it is reached partway through.
    constexpr size_t kPagesetPages = 2 * kLimitPages;
    desktop::PagesetHandle pages;
    desktop::VmarHandle vmar;
    uintptr_t at = 0;
    if (desktop::base::pagesetCreate(kPagesetPages * kPageSize, 0, &pages) !=
            desktop::SystemCallError::kSuccess ||
        desktop::base::pagesetAlloc(pages, 0, kPagesetPages * kPageSize) !=
            desktop::SystemCallError::kSuccess ||
        desktop::base::vmarReserve(desktop::kCurrentAddressSpace, kPagesetPages * kPageSize, &at,
                                   &vmar) != desktop::SystemCallError::kSuccess) {
      return 6;
    }

    desktop::VmarMapRequest request{};
    request.vmar = vmar;
    request.size = kPagesetPages * kPageSize;
    request.protection = desktop::MemoryPermissions::kReadWrite;
    request.cache = desktop::MemoryCache::kWriteBack;
    request.pageset = pages;
    if (desktop::base::vmarMap(&request, &at) != desktop::SystemCallError::kSuccess) {
      return 7;
    }

    auto bytes = reinterpret_cast<volatile char *>(at);
    for (size_t page = 0; page < kPagesetPages; ++page) {
      bytes[page * kPageSize] = 1;
    }

    // Every page touched and still running: the pageset was not counted.
    return 8;
  }

  for (;;) {
    auto chunk = mmap(nullptr, kChunkPages * kPageSize, PROT_READ | PROT_WRITE, kAnonymous, -1, 0);
    if (chunk == MAP_FAILED) {
      // Address space does not run out here, so a refusal means the mapping call failed for another
      // reason. The limit is not reported this way: it ends the process at a fault.
      return 3;
    }

    // Touched, since an untouched page costs nothing.
    auto bytes = static_cast<volatile char *>(chunk);
    for (size_t page = 0; page < kChunkPages; ++page) {
      bytes[page * kPageSize] = 1;
    }
  }
}

// A program over its kernel memory limit, which it lowers itself: its calls that would hold more
// are refused, and it can lower but not raise the limit. Returns zero if every check held, and the
// number of the first that did not otherwise.
static int kernelLimitChild() {
  desktop::ProcessMemoryInfo info = {};
  if (desktop::base::processMemoryInfo(desktop::kCurrentProcess, &info) !=
      desktop::SystemCallError::kSuccess) {
    return 2;
  }

  // Every process starts with a limit.
  if (!info.kernelLimit || (info.kernelBytes > info.kernelLimit)) {
    return 3;
  }

  // Room for a few full-sized messages beyond what it holds now. Its other threads may take some of
  // it, which only makes the first refusal come sooner.
  constexpr uint64_t kRoom = 256 * 1024;
  uint64_t previous = 0;
  if (desktop::base::processSetLimit(desktop::kCurrentProcess, desktop::ProcessLimit::kKernelBytes,
                                     info.kernelBytes + kRoom,
                                     &previous) != desktop::SystemCallError::kSuccess) {
    return 4;
  }

  // Only another process may raise it again, or lift it.
  uint64_t ignored = 0;
  if ((desktop::base::processSetLimit(desktop::kCurrentProcess, desktop::ProcessLimit::kKernelBytes,
                                      previous,
                                      &ignored) != desktop::SystemCallError::kAccessDenied) ||
      (desktop::base::processSetLimit(desktop::kCurrentProcess, desktop::ProcessLimit::kKernelBytes,
                                      0, &ignored) != desktop::SystemCallError::kAccessDenied)) {
    return 5;
  }

  desktop::ChannelHandle writer;
  desktop::ChannelHandle reader;
  if (desktop::base::channelCreate(&writer, &reader) != desktop::SystemCallError::kSuccess) {
    return 6;
  }

  // Messages nobody reads are the writer's to pay for, until the limit refuses the next. The
  // channel itself would hold a megabyte, so kNoMemory is the limit and not a full queue.
  static char buffer[65536];
  auto status = desktop::SystemCallError::kSuccess;
  int written = 0;
  while ((written < 64) &&
         ((status = desktop::base::channelWrite(writer, buffer, sizeof(buffer), nullptr, 0)) ==
          desktop::SystemCallError::kSuccess)) {
    ++written;
  }

  if (status != desktop::SystemCallError::kNoMemory) {
    return 7;
  }

  // Reading a message gives its charge back, so the next write fits again.
  size_t size = sizeof(buffer);
  size_t handles = 0;
  if ((written < 1) ||
      (desktop::base::channelRead(reader, buffer, &size, nullptr, &handles) !=
       desktop::SystemCallError::kSuccess) ||
      (desktop::base::channelWrite(writer, buffer, sizeof(buffer), nullptr, 0) !=
       desktop::SystemCallError::kSuccess)) {
    return 8;
  }

  // A pageset's page table is kernel memory from the moment it is created, before any page exists:
  // a gigabyte's is two megabytes.
  desktop::PagesetHandle large;
  if (desktop::base::pagesetCreate(size_t{1} << 30, 0, &large) !=
      desktop::SystemCallError::kNoMemory) {
    return 9;
  }

  return 0;
}

// What happens when a process asks for more than it may have.
//
// The child limits itself and runs past the limit, so the fault path ends it: the same teardown an
// out-of-memory kill runs, under the same reserve, from the same place. This checks that it ended,
// that nothing else did, and that the machine still works afterwards.
//
// Process::largest(), which chooses between processes, needs an otherwise empty machine to reach,
// so it is tested as a kernel function in kernel/process/largest_test.cpp.
//
// Run twice: once growing private memory, and once growing a pageset the child created. Returns the
// number of failed checks.
static desktop::base::Async<int> boundedChild(desktop::base::Executor &executor,
                                              desktop::rpc::Loader::Client &loader,
                                              const char *mode) {
  int failures = 0;
  auto request = loader.launchRequest();
  request.setName("TestSuite");
  auto arguments = request.initArguments(2);
  arguments.set(0, "TestSuite");
  arguments.set(1, mode);

  auto response = co_await request.send();
  if (!response.ok()) {
    desktop::base::logError("Launching the bounded child failed with %ld.",
                            static_cast<long>(response.status()));
    co_return 1;
  }

  auto started = response.handles.process.release();
  if (auto status = co_await desktop::base::Awaitable(executor, started);
      status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Waiting for the bounded child failed with %ld.",
                            static_cast<long>(status));
    desktop::base::handleClose(started);
    co_return 1;
  }

  // Ended by the limit. The small codes above are the child reporting that the limit could not be
  // set or was already set, zero would mean it left a loop with no exit, and -1 is what the kernel
  // ends a process over its limit with.
  long code = 0;
  desktop::base::processGetExitCode(started, &code);
  if (code != -1) {
    desktop::base::logError("The bounded child ended with %ld rather than being ended at -1.",
                            code);
    ++failures;
  }

  desktop::base::handleClose(started);

  // The machine is still working. The child's memory was returned when it ended, so an allocation
  // here should succeed.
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

  // Nothing else was ended to make room. Every service this suite has used is still reachable,
  // which the later tests would otherwise discover.
  desktop::base::logInfo("The bounded child (%s) was ended with %ld; %llu page(s) free afterwards.",
                         mode, code, static_cast<unsigned long long>(after.freePages));
  co_return failures;
}

static desktop::base::Task killerClient(desktop::base::Executor &executor,
                                        desktop::rpc::Loader::Client &loader, int &failures) {
  for (auto *mode : {"--exhaust-memory", "--exhaust-pageset"}) {
    failures += co_await boundedChild(executor, loader, mode);
  }

  executor.stop();
}

// Runs kernelLimitChild, which reports through its exit code.
static desktop::base::Task kernelLimitClient(desktop::base::Executor &executor,
                                             desktop::rpc::Loader::Client &loader, int &failures) {
  auto request = loader.launchRequest();
  request.setName("TestSuite");
  auto arguments = request.initArguments(2);
  arguments.set(0, "TestSuite");
  arguments.set(1, "--kernel-limit");

  auto response = co_await request.send();
  if (!response.ok()) {
    desktop::base::logError("Launching the kernel-limited child failed with %ld.",
                            static_cast<long>(response.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto started = response.handles.process.release();
  if (auto status = co_await desktop::base::Awaitable(executor, started);
      status != desktop::SystemCallError::kSuccess) {
    ++failures;
  }

  long code = -1;
  desktop::base::processGetExitCode(started, &code);
  if (code) {
    desktop::base::logError("The kernel-limited child failed check %ld.", code);
    ++failures;
  }

  desktop::base::handleClose(started);
  executor.stop();
}

// Kernel memory charges and their limit, in a child, since a process cannot raise its own limit
// back once lowered. See kernelLimitChild and "Kernel memory charges" in kernel/memory/memory.md.
static int limitsKernelMemory() {
  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("Opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);

  transport.start();
  executor.spawn(kernelLimitClient(executor, loader, failures));
  executor.run();
  transport.close();
  return failures;
}

static int endsAProcessOverItsLimit() {
  desktop::base::Channel channel;
  if (auto status = openService("loader", channel); status != desktop::SystemCallError::kSuccess) {
    debugf("Opening \"loader\" failed with %ld.\n", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);

  transport.start();
  executor.spawn(killerClient(executor, loader, failures));
  executor.run();
  transport.close();
  return failures;
}

// How long each test that has run took, in the order they ran, for finishSuite to report the
// slowest. A headless run has a fixed time limit (tools/run.py --timeout), and this says what to
// look at when a run approaches it.
static std::vector<std::pair<const char *, uint64_t>> testDurations;

static int runTest(const char *name, int (*test)()) {
  auto start = nowMicroseconds();
  auto result = test();
  auto took = nowMicroseconds() - start;
  testDurations.emplace_back(name, took);
  if (result) {
    desktop::base::logError("%s failed with %d failed check(s) after %llu ms.", name, result,
                            static_cast<unsigned long long>(took / 1000));
    printf("Tests failed in %s (%d failed check%s).\n", name, result, result == 1 ? "" : "s");
  } else {
    desktop::base::logDebug("%s passed in %llu ms.", name,
                            static_cast<unsigned long long>(took / 1000));
  }

  return result;
}

// Logs the total time the tests took and the slowest of them.
static void reportTestDurations() {
  uint64_t total = 0;
  for (auto &[name, took] : testDurations) {
    total += took;
  }
  desktop::base::logInfo("%zu test(s) took %llu ms.", testDurations.size(),
                         static_cast<unsigned long long>(total / 1000));

  auto slowest = testDurations;
  std::sort(slowest.begin(), slowest.end(),
            [](auto &left, auto &right) { return left.second > right.second; });
  slowest.resize(std::min<size_t>(slowest.size(), 15));
  for (auto &[name, took] : slowest) {
    desktop::base::logInfo("  %6llu ms  %s", static_cast<unsigned long long>(took / 1000), name);
  }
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
  constexpr size_t kLargeLength = 192 * 1024;
  auto fixturePath = root + "/UsbFixture.txt";
  auto writtenPath = root + "/Written.txt";
  auto largePath = root + "/LargeWrite.bin";

  auto expectedByte = [](size_t offset) {
    return static_cast<unsigned char>((offset * 17 + offset / 4096 + 3) & 0xff);
  };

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
    // FAT has no links, which symlink() reports as EPERM rather than as a failure to write.
    auto linkPath = root + "/Link.txt";
    errno = 0;
    if ((symlink("UsbFixture.txt", linkPath.c_str()) == 0) || (errno != EPERM)) {
      desktop::base::logError("A link on FAT was not refused with EPERM (errno %d).", errno);
      return false;
    }

    auto output = open(writtenPath.c_str(), O_CREAT | O_TRUNC | O_RDWR, 0666);
    if (output < 0 || write(output, kContents, sizeof(kContents) - 1) != sizeof(kContents) - 1 ||
        fsync(output)) {
      if (output >= 0) {
        close(output);
      }
      return false;
    }
    close(output);

    output = open(largePath.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0666);
    if (output < 0) {
      return false;
    }
    if (ftruncate(output, kLargeLength)) {
      close(output);
      return false;
    }
    std::array<unsigned char, 16384> chunk;
    for (size_t offset = 0; offset < kLargeLength; offset += chunk.size()) {
      for (size_t index = 0; index < chunk.size(); ++index) {
        chunk[index] = expectedByte(offset + index);
      }
      if (write(output, chunk.data(), chunk.size()) != static_cast<ssize_t>(chunk.size())) {
        close(output);
        return false;
      }
      // The first fault grants a run of pages. Flushing after only one part was written must not
      // forget the still-writable, clean pages in that grant.
      if (!offset && fsync(output)) {
        close(output);
        return false;
      }
    }
    auto synced = fsync(output) == 0;
    auto closed = close(output) == 0;
    if (!synced || !closed) {
      return false;
    }
  }

  char written[sizeof(kContents)] = {};
  auto saved = open(writtenPath.c_str(), O_RDONLY);
  auto valid = saved >= 0 && read(saved, written, sizeof(kContents) - 1) == sizeof(kContents) - 1 &&
               !memcmp(written, kContents, sizeof(kContents) - 1);
  if (saved >= 0) {
    close(saved);
  }
  if (!valid) {
    return false;
  }

  auto large = open(largePath.c_str(), O_RDONLY);
  if (large < 0) {
    return false;
  }
  std::array<unsigned char, 16384> chunk;
  for (size_t offset = 0; offset < kLargeLength; offset += chunk.size()) {
    if (read(large, chunk.data(), chunk.size()) != static_cast<ssize_t>(chunk.size())) {
      close(large);
      return false;
    }
    for (size_t index = 0; index < chunk.size(); ++index) {
      if (chunk[index] != expectedByte(offset + index)) {
        desktop::base::logError("USB file mismatch at %llu: read %u, expected %u.",
                                static_cast<unsigned long long>(offset + index), chunk[index],
                                expectedByte(offset + index));
        close(large);
        return false;
      }
    }
  }
  unsigned char extra;
  valid = read(large, &extra, 1) == 0;
  return close(large) == 0 && valid;
}

struct HeldBlock {
  std::string name;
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
    item.transport = std::make_unique<desktop::base::rpc::Client>(
        executor, response.handles.device.take(), desktop::rpc::Block::kInterfaceId);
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
    item.transport = std::make_unique<desktop::base::rpc::Client>(
        executor, response.handles.volume.take(), desktop::rpc::Block::kInterfaceId);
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

// Whether the VFS has a volume mounted from `source`, asked until it says `wanted` or about ten
// seconds pass: the VFS learns of membership changes from its own watch, after the partition layer
// has already answered.
static desktop::base::Async<bool> awaitMounted(desktop::rpc::Vfs::Client &vfs,
                                               const std::string &source, bool wanted) {
  timespec pause{0, 50 * 1000 * 1000};
  for (unsigned attempt = 0; attempt < 200; ++attempt) {
    auto listed = co_await vfs.mountsRequest().send();
    if (!listed.ok()) {
      co_return false;
    }

    auto found = false;
    for (auto mount : listed.results().getMounts()) {
      found = found || (source == mount.getSource().cStr());
    }
    if (found == wanted) {
      co_return true;
    }
    nanosleep(&pause, nullptr);
  }
  co_return false;
}

// What the partition layer says of where each partition is, and a claim of the EFI system
// partition: it leaves the membership and the VFS while held, cancels channels opened before it,
// and returns under a new name when released. The build's boot disk has one, named for its FAT
// label; a network boot has none, and the claim is then not tried.
static desktop::base::Task volumeClaimCaller(desktop::base::Executor &executor,
                                             desktop::rpc::VolumeRegistry::Client &volumes,
                                             desktop::rpc::Vfs::Client &vfs, int &failures) {
  constexpr const char *kEspType = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";

  auto listed = co_await volumes.listRequest().send();
  if (!listed.ok()) {
    debugf("  listing volumes failed with %ld.\n", static_cast<long>(listed.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  auto names = copyNames(listed.results().getVolumes());
  std::string esp;
  std::string espGuid;
  for (const auto &name : names) {
    auto request = volumes.describeRequest();
    request.setName(name.c_str());
    auto described = co_await request.send();
    if (!described.ok()) {
      debugf("  describing %s failed with %ld.\n", name.c_str(),
             static_cast<long>(described.status()));
      ++failures;
      continue;
    }

    auto place = described.results().getDescription();
    auto gpt = place.getScheme() == ::Scheme::GPT;
    debugf("  %s: %s %s, %llu blocks at %llu, type %s%02x, \"%s\" %s\n", name.c_str(),
           place.getDisk().cStr(), gpt ? "GPT" : "MBR",
           static_cast<unsigned long long>(place.getBlockCount()),
           static_cast<unsigned long long>(place.getFirstBlock()), place.getTypeGuid().cStr(),
           place.getMbrType(), place.getName().cStr(), place.getUniqueGuid().cStr());

    // A GUID is 36 characters in canonical form, and an MBR partition has a type byte instead.
    auto consistent = std::string_view(place.getDisk().cStr()).starts_with("block/") &&
                      place.getBlockCount() && place.getBlockSize() &&
                      (gpt ? (place.getTypeGuid().size() == 36 &&
                              place.getUniqueGuid().size() == 36 && !place.getMbrType())
                           : (place.getMbrType() && !place.getTypeGuid().size()));
    if (!consistent) {
      debugf("  that description is not self-consistent.\n");
      ++failures;
    }

    if (gpt && (place.getTypeGuid() == kEspType) && (place.getName() == "BOOT")) {
      esp = name;
      espGuid = place.getUniqueGuid().cStr();
    }
  }

  if (esp.empty()) {
    debugf("  no EFI system partition named BOOT, so no claim is tried.\n");
    executor.stop();
    co_return;
  }

  if (!co_await awaitMounted(vfs, esp, true)) {
    debugf("  %s was never mounted to begin with.\n", esp.c_str());
    ++failures;
    executor.stop();
    co_return;
  }

  auto held = co_await holdVolumes(executor, volumes, {esp});
  auto claimRequest = volumes.claimRequest();
  claimRequest.setName(esp.c_str());
  auto claimed = co_await claimRequest.send();
  if (held.size() != 1 || !claimed.ok()) {
    debugf("  opening and claiming %s failed with %ld.\n", esp.c_str(),
           static_cast<long>(claimed.status()));
    ++failures;
    executor.stop();
    co_return;
  }

  {
    desktop::base::rpc::Client transport(executor, claimed.handles.volume.take(),
                                         desktop::rpc::Block::kInterfaceId);
    desktop::rpc::Block::Client block(transport);
    transport.start();

    if (!co_await heldBlockCanceled(held[0])) {
      debugf("  a channel opened before the claim still answers.\n");
      ++failures;
    }

    auto after = co_await volumes.listRequest().send();
    auto gone = after.ok();
    for (auto name : after.results().getVolumes()) {
      gone = gone && (esp != name.cStr());
    }
    if (!gone) {
      debugf("  %s is still listed while claimed.\n", esp.c_str());
      ++failures;
    }

    if (!co_await awaitMounted(vfs, esp, false)) {
      debugf("  the VFS kept %s mounted while it was claimed.\n", esp.c_str());
      ++failures;
    }

    // The holder can read and write: block 0 back to itself, then a flush.
    constexpr size_t kSize = 0x1000;
    LentBuffer buffer;
    auto lent = co_await borrowBuffer(block, kSize, buffer);
    auto read = block.readRequest();
    read.setBlock(0);
    read.setCount(1);
    read.setBuffer(buffer.id);
    read.setOffset(0);
    auto readAnswer = co_await read.send();

    auto write = block.writeRequest();
    write.setBlock(0);
    write.setCount(1);
    write.setBuffer(buffer.id);
    write.setOffset(0);
    auto writeAnswer = co_await write.send();
    auto flushAnswer = co_await block.flushRequest().send();
    if (!lent || !readAnswer.ok() || !writeAnswer.ok() || !flushAnswer.ok()) {
      debugf("  the claim's own channel failed: read %ld, write %ld, flush %ld.\n",
             static_cast<long>(readAnswer.status()), static_cast<long>(writeAnswer.status()),
             static_cast<long>(flushAnswer.status()));
      ++failures;
    }

    transport.stop();
  }

  // Released: the same partition under a name the VFS has not seen, mounted again.
  std::string returned;
  timespec pause{0, 50 * 1000 * 1000};
  for (unsigned attempt = 0; attempt < 200 && returned.empty(); ++attempt) {
    auto after = co_await volumes.listRequest().send();
    if (after.ok()) {
      for (auto name : after.results().getVolumes()) {
        auto request = volumes.describeRequest();
        request.setName(name);
        auto described = co_await request.send();
        if (described.ok() && (described.results().getDescription().getUniqueGuid() == espGuid)) {
          returned = name.cStr();
        }
      }
    }
    if (returned.empty()) {
      nanosleep(&pause, nullptr);
    }
  }

  debugf("  %s returned as %s.\n", esp.c_str(), returned.c_str());
  if (returned.empty() || (returned == esp)) {
    debugf("  a released partition has to come back under a new name.\n");
    ++failures;
  } else if (!co_await awaitMounted(vfs, returned, true)) {
    debugf("  the VFS did not mount %s again.\n", returned.c_str());
    ++failures;
  }

  executor.stop();
}

static int useVolumeClaim() {
  debugf("Describing and claiming partitions:\n");

  desktop::base::Channel volumesChannel;
  desktop::base::Channel vfsChannel;
  if (openService("volumes", volumesChannel) != desktop::SystemCallError::kSuccess ||
      openService("vfs", vfsChannel) != desktop::SystemCallError::kSuccess) {
    debugf("  opening \"volumes\" or \"vfs\" failed.\n");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client volumesTransport(executor, std::move(volumesChannel),
                                              desktop::rpc::VolumeRegistry::kInterfaceId);
  desktop::rpc::VolumeRegistry::Client volumes(volumesTransport);
  desktop::base::rpc::Client vfsTransport(executor, std::move(vfsChannel),
                                          desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(vfsTransport);

  volumesTransport.start();
  vfsTransport.start();
  executor.spawn(volumeClaimCaller(executor, volumes, vfs, failures));
  executor.run();

  volumesTransport.close();
  vfsTransport.close();
  return failures;
}

// Logs each line a program printed, so a headless run's console shows what it said.
static void logOutput(const char *program, const std::string &output) {
  size_t at = 0;
  while (at < output.size()) {
    auto end = output.find('\n', at);
    if (end == std::string::npos) {
      end = output.size();
    }
    desktop::base::logInfo("%s: %.*s", program, static_cast<int>(end - at), output.data() + at);
    at = end + 1;
  }
}

// The first boot of tools/run.py --install: a network boot with a blank disk attached, which
// installs this build onto it and ends. The installed command line asks the second boot, from
// that disk alone, to check where it came from; see useInstalledSystem.
static int installSystem() {
  int failures = 0;
  long code = 0;
  constexpr const char *kProgram = "/Desktop/Apps/sysinstall";

  // The first slot of tools/run.py's Install.disk, whose unique GUID tools/gpt.py derives from
  // "partition:empty0", so no disk made any other way has it. The install below writes whatever
  // disk has slots, so a line naming this mode on any other machine installs nothing.
  constexpr const char *kTestSlot = "a228577f-ab91-5ada-8e01-27f826d485ab";

  auto listed = runToybox({kProgram, "--list"}, code, failures);
  logOutput("sysinstall --list", listed);
  failures += code != 0;
  if (listed.find(kTestSlot) == std::string::npos) {
    desktop::base::logError("installtest=write installs only onto the disk tools/run.py --install "
                            "attaches, and this machine has none; nothing was written.");
    return failures + 1;
  }

  auto dry = runToybox({kProgram, "--dry-run"}, code, failures);
  logOutput("sysinstall --dry-run", dry);
  failures += (code != 0) || (dry.find("Nothing was written") == std::string::npos);

  // A partition that does not exist is refused, and so is the running system volume, which is a
  // RAM disk here and has no GUID to name it by.
  runToybox({kProgram, "--slot", "00000000-0000-0000-0000-000000000000"}, code, failures);
  failures += code == 0;

  // --reboot restarts only after an install, which a dry run never is.
  runToybox({kProgram, "--dry-run", "--reboot"}, code, failures);
  failures += code == 0;

  auto line = desktop::base::commandLine();
  auto at = line.find("installtest=write");
  if (at == std::string::npos) {
    return failures + 1;
  }
  line.replace(at, strlen("installtest=write"), "installtest=boot");

  auto installed = runToybox({kProgram, "--removable", "--command-line", line}, code, failures);
  logOutput("sysinstall", installed);
  failures += code != 0;

  // QEMU's NVMe controller takes Dataset Management, so the slot past the volume is discarded.
  if (installed.find("discarded the rest of the slot") == std::string::npos) {
    desktop::base::logError("sysinstall did not discard the rest of the slot it wrote.");
    ++failures;
  }
  return failures;
}

// The second boot of tools/run.py --install: the system volume is the slot the first boot wrote,
// on the NVMe disk it installed to, and the EFI system partition kept the file standing in for
// another system's.
static desktop::base::Task installedCaller(desktop::base::Executor &executor,
                                           desktop::rpc::VolumeRegistry::Client &volumes,
                                           desktop::rpc::Vfs::Client &vfs, int &failures) {
  auto mounted = co_await vfs.mountsRequest().send();
  std::string systemSource;
  std::string espTarget;
  if (mounted.ok()) {
    for (auto mount : mounted.results().getMounts()) {
      if (mount.getTarget() == "/Desktop") {
        systemSource = mount.getSource().cStr();
      } else if (mount.getLabel() == "EFI") {
        espTarget = mount.getTarget().cStr();
      }
    }
  }

  auto request = volumes.describeRequest();
  request.setName(systemSource.c_str());
  auto described = co_await request.send();
  if (!described.ok() || (described.results().getDescription().getMedium() != ::Medium::NVME) ||
      (described.results().getDescription().getName() != "Desktop System")) {
    desktop::base::logError("/Desktop is %s, not the slot the install wrote.",
                            systemSource.c_str());
    ++failures;
  }

  std::error_code error;
  for (const auto *path : {"/EFI/Other/Other.efi", "/EFI/DesktopOS/Boot.img",
                           "/EFI/DesktopOS/CommandLine.txt", "/EFI/BOOT/Kernel"}) {
    if (espTarget.empty() || !std::filesystem::exists(espTarget + path, error)) {
      desktop::base::logError("The EFI system partition has no %s.", path);
      ++failures;
    }
  }

  executor.stop();
}

// The end of the second boot of tools/run.py --install installs the same build again, fetched from
// tools/run.py's HTTP fixture as tools/publish.py serves it. A manifest naming a file that is not
// the one served is refused before anything is written, the build the disk already boots is
// recognized, and --reinstall writes it into the other slot, whose seal the file system verifies
// before the EFI system partition changes.
static int installFetchedSystem() {
  int failures = 0;
  long code = 0;
  constexpr const char *kProgram = "/Desktop/Apps/sysinstall";
  auto port = desktop::base::commandLineOption("nethttp");
  if (!port) {
    desktop::base::logError(
        "installtest=boot needs the HTTP fixture tools/run.py names as nethttp.");
    return 1;
  }
  auto source = "http://10.0.2.2:" + *port + "/install/";

  auto expect = [&](const char *name, const std::string &output, bool succeeds,
                    const char *saying) {
    logOutput(name, output);
    if (((code == 0) != succeeds) || (output.find(saying) == std::string::npos)) {
      desktop::base::logError("%s exited with %ld, and was expected to say \"%s\".", name, code,
                              saying);
      ++failures;
    }
  };

  expect("sysinstall --from broken",
         runToybox({kProgram, "--from", source + "broken/", "--dry-run"}, code, failures), false,
         "is not the file the manifest names");
  expect("sysinstall --from", runToybox({kProgram, "--from", source}, code, failures), true,
         "is already installed");
  expect("sysinstall --update --reinstall",
         runToybox({kProgram, "--update", "--reinstall"}, code, failures), true,
         "matches its seal");
  expect("sysinstall --update", runToybox({kProgram, "--update"}, code, failures), true,
         "is already installed");

  // The data volume persists between runs, and so would the source.
  desktop::settings::Diagnostic error;
  auto store = desktop::settings::domain::open({}, "system.install", error);
  if (!store || !store->reset("source", error) || !store->save(error)) {
    desktop::base::logError("system.install.source could not be reset: %s", error.format().c_str());
    ++failures;
  }
  return failures;
}

static int useInstalledSystem() {
  desktop::base::Channel volumesChannel;
  desktop::base::Channel vfsChannel;
  if (openService("volumes", volumesChannel) != desktop::SystemCallError::kSuccess ||
      openService("vfs", vfsChannel) != desktop::SystemCallError::kSuccess) {
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client volumesTransport(executor, std::move(volumesChannel),
                                              desktop::rpc::VolumeRegistry::kInterfaceId);
  desktop::rpc::VolumeRegistry::Client volumes(volumesTransport);
  desktop::base::rpc::Client vfsTransport(executor, std::move(vfsChannel),
                                          desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(vfsTransport);
  volumesTransport.start();
  vfsTransport.start();
  executor.spawn(installedCaller(executor, volumes, vfs, failures));
  executor.run();

  volumesTransport.close();
  vfsTransport.close();
  return failures;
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
  desktop::base::rpc::Client rootTransport(executor, rootAnswer.handles.root.take(),
                                           desktop::rpc::Directory::kInterfaceId);
  desktop::rpc::Directory::Client root(rootTransport);
  rootTransport.start();
  auto openedFile = co_await desktop::vfs::openPath(
      executor, root, "/Volumes/USBTEST/UsbFixture.txt", rootAnswer.results().getDevice());
  if (!openedFile.ok() || !openedFile.file.valid()) {
    ++failures;
    executor.stop();
    co_return;
  }
  desktop::base::rpc::Client fileTransport(executor, std::move(openedFile.file),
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
      co_await desktop::base::Awaitable(executor, childAnswer.handles.process.handle()) !=
          desktop::SystemCallError::kSuccess) {
    ++failures;
    executor.stop();
    co_return;
  }
  long childCode = 0;
  desktop::base::processGetExitCode(childAnswer.handles.process.handle(), &childCode);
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
  // The mount point is the same path as before but the volume behind it is new. A name is reserved
  // only while something is mounted under it, so a stick that is removed and reinserted is at
  // /Volumes/USBTEST again, with a new device, mount point inode and registry names, since it is a
  // different volume with the same label.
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
// Neither QEMU machine has a battery and a laptop does, so either answer passes. This checks the
// rules the service promises for any reading (see Battery in services/power/power.capnp) and logs
// each reading, since only a person can check the figures against the machine.
static int readAcpiBatteries() {
#ifndef __x86_64__
  return 0;
#else
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  desktop::base::Channel devices;
  if (auto status = openService("devices", devices); status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI-POWER: opening \"devices\" failed with %ld.",
                            static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  desktop::base::Channel device;
  {
    desktop::base::rpc::Client transport(executor, std::move(devices),
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(openDevice(executor, registry, "firmware/0", device, failures));
    executor.run();
    transport.stop();
  }

  if (!device.valid()) {
    return 0;
  }

  desktop::base::rpc::Client transport(executor, std::move(device),
                                       desktop::rpc::Acpi::kInterfaceId);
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

        // The path distinguishes two batteries.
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

        // A percentage requires a last full charge from the firmware.
        if ((percent != 255) && (battery.getLastFull() == 0)) {
          desktop::base::logError("ACPI-POWER: %s has a percentage and no last full charge.",
                                  path.c_str());
          ++failures;
        }

        // A time requires a rate from the firmware.
        if ((battery.getRate() == 0) && (battery.getSeconds() != 0)) {
          desktop::base::logError("ACPI-POWER: %s has a time remaining and no rate.", path.c_str());
          ++failures;
        }

        // An empty bay is not read, so every figure must be the default.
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

      // `online` is meaningless without an adapter, and the service leaves it false.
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

// Asks the firmware to evaluate a namespace object, through the ACPI service's interface on
// firmware/0.
//
// Checks the path an ordinary caller takes and the handoff underneath it: the call arrives on the
// service's executor, is passed to the thread that owns the interpreter, and the reply is written
// on the executor once that thread finishes. A service that ran the interpreter on its executor
// would also answer this, but would stop answering everything else while a control method slept.
static int evaluateAcpiObject() {
#ifndef __x86_64__
  return 0;
#else
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  desktop::base::Channel devices;
  if (auto status = openService("devices", devices); status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI: opening \"devices\" failed with %ld.",
                            static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  desktop::base::Channel device;
  {
    desktop::base::rpc::Client transport(executor, std::move(devices),
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(openDevice(executor, registry, "firmware/0", device, failures));
    executor.run();
    transport.stop();
  }

  if (!device.valid()) {
    // A machine with no ACPI has no firmware/0 and nothing to ask.
    return 0;
  }

  desktop::base::rpc::Client transport(executor, std::move(device),
                                       desktop::rpc::Acpi::kInterfaceId);
  desktop::rpc::Acpi::Client firmware(transport);
  transport.start();
  executor.spawn([](desktop::base::Executor &executor, desktop::rpc::Acpi::Client &firmware,
                    int &failures) -> desktop::base::Task {
    // The three shapes evaluate must carry: an integer, a buffer, and a package containing
    // packages. Every machine with an ACPI namespace has all three, so this checks the encoding
    // rather than what a particular firmware returns.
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
        // Every routing table entry is a package of four, which shows the nesting survived encoding
        // rather than being flattened.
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

    // The lid query must answer even on a desktop with no lid. Exercise the command-thread
    // handoff without depending on the machine's device list or its current lid position.
    auto lid = co_await firmware.lidRequest().send();
    if (!lid.ok()) {
      desktop::base::logError("ACPI: reading the lid failed with %ld.",
                              static_cast<long>(lid.status()));
      ++failures;
    }

    // A missing object must be refused rather than answered with something that could be mistaken
    // for a reading.
    auto missing = firmware.evaluateRequest();
    missing.setPath("\\_SB.NOPE._STA");
    if ((co_await missing.send()).ok()) {
      desktop::base::logError("ACPI: evaluating an object that does not exist answered anyway.");
      ++failures;
    }

    // A table every ACPI machine has, whole: its header names it and gives the size returned.
    auto fadt = firmware.tableRequest();
    fadt.setSignature("FACP");
    fadt.setInstance(1);
    auto table = co_await fadt.send();
    if (!table.ok()) {
      desktop::base::logError("ACPI: reading the FADT failed with %ld.",
                              static_cast<long>(table.status()));
      ++failures;
    } else {
      auto size = static_cast<size_t>(table.results().getSize());
      auto rounded = (size + 4095) & ~size_t{4095};
      desktop::base::Pageset pages(table.handles.pages.release());
      auto mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, rounded);
      auto *bytes = reinterpret_cast<const uint8_t *>(
          mapping.map(pages, rounded, desktop::MemoryPermissions::kRead,
                      desktop::MemoryCache::kWriteBack, 0, mapping.start()));
      uint32_t length = 0;
      memcpy(&length, bytes + 4, sizeof(length));
      if ((size < 36) || memcmp(bytes, "FACP", 4) || (length != size)) {
        desktop::base::logError("ACPI: the FADT came back as %zu bytes headed %.4s, length %u.",
                                size, reinterpret_cast<const char *>(bytes), length);
        ++failures;
      }
    }
    auto absent = firmware.tableRequest();
    absent.setSignature("NOPE");
    absent.setInstance(1);
    auto refused = co_await absent.send();
    if (refused.ok() || (refused.status() != desktop::SystemCallError::kNotFound)) {
      desktop::base::logError("ACPI: reading a table that does not exist answered %ld.",
                              static_cast<long>(refused.status()));
      ++failures;
    }

    executor.stop();
  }(executor, firmware, failures));

  executor.run();
  transport.stop();

  return failures ? 1 : 0;
#endif
}

// Whether the display is the firmware's framebuffer, which refuses to suspend, and following the
// Power service through a suspend; see suspend.cpp.
namespace desktop::suspend_test {
bool firmwareDisplay();
desktop::base::Task followSuspend(desktop::rpc::Power::Client &power, bool refuses,
                                  const char *what, bool &settled, int &failures,
                                  std::function<void()> finish);
} // namespace desktop::suspend_test

// Has the emulator press the power button, waits for the ACPI service to report it, and then for
// the suspend the Power service starts for it to finish.
//
// This checks the whole event path: QEMU raises the fixed event, the kernel delivers the line to
// the interrupt object the Device Manager created, the service's interrupt thread wakes and calls
// into the interpreter, ACPICA dispatches to the handler that counts the press, and a caller parked
// in watch() is woken through the executor's port. The harness wakes the machine once QEMU reports
// it asleep. On the hardware device set the firmware's display refuses to suspend, and the attempt
// failing is what is expected.
//
// A deadlock anywhere there would hang the service, so this gives up after a timeout and fails
// rather than waiting for the harness to time out the boot, which would not say which step was
// reached.
static int watchAcpiPowerButton() {
#ifndef __x86_64__
  return 0;
#else
  // run.py attaches this fixture only for a headless test run, where it watches the console and
  // acts on the marker below through QMP. On a physical machine nothing outside the guest can press
  // the button, so the test is skipped.
  struct stat harness = {};
  if (stat("/Volumes/USBTEST/UsbFixture.txt", &harness)) {
    return 0;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  desktop::base::Channel devices;
  if (auto status = openService("devices", devices); status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI: opening \"devices\" failed with %ld.",
                            static_cast<long>(status));
    return 1;
  }

  int failures = 0;
  desktop::base::Channel device;
  {
    desktop::base::rpc::Client transport(executor, std::move(devices),
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(openDevice(executor, registry, "firmware/0", device, failures));
    executor.run();
    transport.stop();
  }

  if (!device.valid()) {
    // A machine with no ACPI has no firmware/0 and no events to wait for.
    return 0;
  }

  desktop::base::Channel powerChannel;
  if (auto status = openService("power", powerChannel);
      status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI: opening \"power\" failed with %ld.", static_cast<long>(status));
    return 1;
  }

  auto refuses = desktop::suspend_test::firmwareDisplay();

  desktop::TimerHandle timer;
  if (desktop::base::timerCreate(&timer) != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("ACPI: there is no timer to give up with.");
    return 1;
  }

  desktop::base::rpc::Client transport(executor, std::move(device),
                                       desktop::rpc::Acpi::kInterfaceId);
  desktop::rpc::Acpi::Client firmware(transport);
  transport.start();

  desktop::base::rpc::Client powerTransport(executor, std::move(powerChannel),
                                            desktop::rpc::Power::kInterfaceId);
  desktop::rpc::Power::Client power(powerTransport);
  powerTransport.start();

  bool answered = false;
  bool settled = false;
  auto finish = [&executor, &answered, &settled] {
    if (answered && settled) {
      executor.stop();
    }
  };

  // Started first, so its first watch is sent before the button is pressed.
  executor.spawn(desktop::suspend_test::followSuspend(power, refuses, "the power button's suspend",
                                                      settled, failures, finish));

  // Parked before the button is pressed. This is not required, since watch answers at once for an
  // event that already happened, but it is the order a caller would use.
  executor.spawn([](desktop::rpc::Acpi::Client &firmware, bool &answered, int &failures,
                    std::function<void()> finish) -> desktop::base::Task {
    auto request = firmware.watchRequest();
    request.setSeen(0);

    // Only now, since the harness presses the button when it reads this, and nothing should be
    // pressed before a listener is waiting.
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

    finish();
  }(firmware, answered, failures, finish));

  // Generous, since the press crosses a process, three threads and an emulator, and the suspend
  // every device's driver twice.
  executor.spawn([](desktop::base::Executor &executor, desktop::TimerHandle timer, bool &answered,
                    bool &settled, int &failures) -> desktop::base::Task {
    desktop::base::timerSet(timer,
                            desktop::base::systemDeadline(
                                desktop::base::deadlineAfter(std::chrono::microseconds(10000000))),
                            0);
    co_await desktop::base::Awaitable(executor, timer);
    if (!answered) {
      desktop::base::logError("ACPI: no event arrived, so something between the line and the "
                              "interpreter is stuck.");
      ++failures;
      executor.stop();
      co_return;
    }

    desktop::base::timerSet(timer,
                            desktop::base::systemDeadline(
                                desktop::base::deadlineAfter(std::chrono::microseconds(60000000))),
                            0);
    co_await desktop::base::Awaitable(executor, timer);
    if (!settled) {
      desktop::base::logError("Power: the power button's suspend did not finish within a minute.");
      ++failures;
      executor.stop();
    }
  }(executor, timer, answered, settled, failures));

  executor.run();
  powerTransport.stop();
  transport.stop();
  desktop::base::handleClose(timer);

  return failures ? 1 : 0;
#endif
}

// One driver process takes every controller its manifest matches, not only the first it is offered.
// run.py attaches the USB stick only to a headless test run, and the build gives that machine two
// xHCI controllers, as the HP laptop has; elsewhere how many there are is unknown, so the test is
// skipped.
static int bindEveryXhci() {
  struct stat harness = {};
  if (stat("/Volumes/USBTEST/UsbFixture.txt", &harness)) {
    return 0;
  }

  desktop::base::Channel channel;
  if (auto status = openService("devices", channel); status != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Opening \"devices\" failed with %ld.", static_cast<long>(status));
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client devices(transport);
  transport.start();
  executor.spawn([](desktop::base::Executor &executor,
                    desktop::rpc::DeviceRegistry::Client &devices,
                    int &failures) -> desktop::base::Task {
    auto request = devices.describeRequest();
    request.setClass("bus");
    auto response = co_await request.send();
    unsigned taken = 0;
    if (response.ok()) {
      for (auto device : response.results().getDevices()) {
        if (std::string_view(device.getDriver().cStr()) == "driver.xhci") {
          ++taken;
        }
      }
    }
    if (taken != 2) {
      desktop::base::logError("driver.xhci took %u of the machine's two xHCI controllers.", taken);
      ++failures;
    }
    executor.stop();
  }(executor, devices, failures));
  executor.run();
  transport.stop();
  return failures;
}

static int useUsbHotplug() {
  struct stat usb = {};
  if (stat("/Volumes/USBTEST", &usb)) {
    return 0;
  }

  desktop::base::Channel deviceChannel;
  desktop::base::Channel volumeChannel;
  desktop::base::Channel vfsChannel;
  desktop::base::Channel loaderChannel;
  if ((openService("devices", deviceChannel) != desktop::SystemCallError::kSuccess) ||
      (openService("volumes", volumeChannel) != desktop::SystemCallError::kSuccess) ||
      (openService("vfs", vfsChannel) != desktop::SystemCallError::kSuccess) ||
      (openService("loader", loaderChannel) != desktop::SystemCallError::kSuccess)) {
    return 1;
  }

  desktop::base::Executor executor;
  int failures = 0;
  desktop::base::rpc::Client deviceTransport(executor, std::move(deviceChannel),
                                             desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client devices(deviceTransport);
  desktop::base::rpc::Client volumeTransport(executor, std::move(volumeChannel),
                                             desktop::rpc::VolumeRegistry::kInterfaceId);
  desktop::rpc::VolumeRegistry::Client volumes(volumeTransport);
  desktop::base::rpc::Client vfsTransport(executor, std::move(vfsChannel),
                                          desktop::rpc::Vfs::kInterfaceId);
  desktop::rpc::Vfs::Client vfs(vfsTransport);
  desktop::base::rpc::Client loaderTransport(executor, std::move(loaderChannel),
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
  deviceTransport.close();
  volumeTransport.close();
  vfsTransport.close();
  loaderTransport.close();
  return failures;
}

int useAudio();
int useEthernet();
int useWireless();
int useWirelessService();
int useNetwork();
static int useNetworkUtilities();
int useSockets();
int useNameResolution();
int useTemporaryFiles();
int useSymbolicLinks(const std::string &dataRoot);
int benchmarkDescriptors();
int useConcurrentDescriptors();
int usePositionedTransfers();
int useDeclaredUse(const std::string &root);
int useDevices();
int useClock();
int useTimeZones();
int useUnicodeLocale();
int useTextLibraries();
int useUnicodeNames(const std::vector<std::string> &roots);
int useExecutorQueue();
int useExecutorThreads();
int useOpenSsl();
int useSuspend(const std::string &dataRoot);
int useIdleSleep();
int useWallpaper();

static int finishSuite();

int main(int argc, char *argv[], char *[]) {
  if ((argc == 2) && !strcmp(argv[1], "--usb-stale-map")) {
    return usbStaleMappingChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--exhaust-memory")) {
    return exhaustMemoryChild(false);
  }
  if ((argc == 2) && !strcmp(argv[1], "--exhaust-pageset")) {
    return exhaustMemoryChild(true);
  }
  if ((argc == 2) && !strcmp(argv[1], "--kernel-limit")) {
    return kernelLimitChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--terminal")) {
    return terminalChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--hung-up-streams")) {
    return hungUpStreamsChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--held-stream-read")) {
    return heldStreamReadChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--local-socket-child")) {
    return desktop::localSocketChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--nonblocking-stream")) {
    return nonblockingStreamChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--concurrent-fills")) {
    return concurrentFillsChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--opened-object-fault")) {
    return openedObjectFaultChild();
  }
  if ((argc == 2) && !strcmp(argv[1], "--stack-overflow")) {
    return stackOverflowChild();
  }
  if ((argc == 2) && !strncmp(argv[1], "--execute=", 10)) {
    return executeMemoryChild(argv[1] + 10);
  }
  if ((argc == 2) && !strncmp(argv[1], "--sqlite=", 9)) {
    return desktop::sqlite_test::sqliteChild(argv[1] + 9);
  }
  if ((argc == 2) && !strncmp(argv[1], "--shared-files=", 15)) {
    return desktop::shared_files_test::sharedFilesChild(argv[1] + 15);
  }
  if ((argc == 2) && !strncmp(argv[1], "--exception=", 12)) {
    return desktop::exceptionChild(argv[1] + 12);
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

  // Benchmarks rather than checks, so only when asked.
  if (measuring("writes")) {
    if (auto result = runTest("measureWrites", measureWrites)) {
      return result;
    }
  }
  if (measuring("fatwrites")) {
    if (auto result = runTest("measureFatWrites", measureFatWrites)) {
      return result;
    }
  }

  // tools/run.py --install boots twice: once to install, and once from what was installed.
  auto install = bootOption("installtest", "");
  if (install == "write") {
    if (auto result = runTest("installSystem", installSystem)) {
      return result;
    }
    return finishSuite();
  }
  if (install == "boot") {
    if (auto result = runTest("useInstalledSystem", useInstalledSystem)) {
      return result;
    }
  }

  if (auto result = runTest("kept log", useKeptLog)) {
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

  // Three handles that name nothing, which the call must refuse rather than act on whatever the
  // value indexes: zero, which a caller that never initialized the value passes; a well-formed
  // handle for generation one of the last possible slot, which the table would have to be full to
  // reach; and a value too wide to be a handle. All three are kBadFile, EBADF, 9.
  //
  // The last slot rather than the first, which the C library's reservation occupies: the handle
  // must be one nothing will fill, and slot zero goes to whatever a process opens first.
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

  // After the calls it wraps and before everything else, so a failure here points at the wrappers
  // rather than what they call.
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

  if (auto result = runTest("setThreadLatency", setThreadLatency)) {
    return result;
  }

  if (auto result = runTest("setProcessPriority", setProcessPriority)) {
    return result;
  }

  if (auto result = runTest("setThreadPriority", setThreadPriority)) {
    return result;
  }

  if (auto result = runTest("usePort", usePort)) {
    return result;
  }

  if (auto result = runTest("useHandleDescriptors", useHandleDescriptors)) {
    return result;
  }
  if (auto result = runTest("useChannel", useChannel)) {
    return result;
  }
  if (auto result = runTest("useChannelReceive", useChannelReceive)) {
    return result;
  }

  if (auto result = runTest("useBindings", useBindings)) {
    return result;
  }

  if (auto result = runTest("raceEmptyReads", raceEmptyReads)) {
    return result;
  }

  if (auto result = runTest("useTimers", useTimers)) {
    return result;
  }

  if (auto result = runTest("events", desktop::testEvents)) {
    return result;
  }

  if (auto result = runTest("channel calls", desktop::testChannelCall)) {
    return result;
  }

  if (auto result = runTest("handle info", desktop::testHandleInfo)) {
    return result;
  }

  if (auto result = runTest("signals", desktop::testSignals)) {
    return result;
  }

  if (auto result = runTest("poll", desktop::testPoll)) {
    return result;
  }

  if (auto result = runTest("epoll", desktop::testEpoll)) {
    return result;
  }

  if (auto result = runTest("localSockets", desktop::testLocalSockets)) {
    return result;
  }

  if (auto result = runTest("useFutexes", useFutexes)) {
    return result;
  }

  if (auto result = runTest("useFutexWakeTimeoutRace", useFutexWakeTimeoutRace)) {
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

  if (auto result = runTest("testRpcHandleCleanup", desktop::testRpcHandleCleanup)) {
    return result;
  }

  // The last system exercises, since they need something outside this process to answer; everything
  // above holds both ends of what it tests.
  //
  // The namespace is first because everything below is reached through it. That this program is
  // running already shows the handover happened: the Loader mounts /Desktop and adopts its catalog
  // before starting anything, so a running image came from the volume.
  if (auto result = runTest("useNamespace", useNamespace)) {
    return result;
  }

  // Writing through the namespace, to the build's scratch data volume.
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

  // After the Loader has launched a program and before anything is asked of the system volume:
  // opening an object uses the same walk as a launch, so a failure here points at that walk rather
  // than at whatever comes next.
  if (auto result = runTest("runtime objects", desktop::testRuntimeObjects)) {
    return result;
  }

  if (auto result = runTest("faults in labelled memory", faultsInLabelledMemory)) {
    return result;
  }

  if (auto result = runTest("no execution from read/write memory", executesNoData)) {
    return result;
  }

  if (auto result = runTest("debug traps in ring three", debugTrapsEndTheProcess)) {
    return result;
  }

  if (auto result = runTest("exceptions", desktop::testExceptions)) {
    return result;
  }

  if (auto result = runTest("useLoader", useLoader)) {
    return result;
  }

  if (auto result = runTest("useServices", useServices)) {
    return result;
  }

  if (auto result = runTest("useServicePriority", useServicePriority)) {
    return result;
  }

  if (auto result = runTest("useRegistryChannels", useRegistryChannels)) {
    return result;
  }

  if (auto result = runTest("useRedirection", useRedirection)) {
    return result;
  }

  if (auto result = runTest("useStreamHangup", useStreamHangup)) {
    return result;
  }

  if (auto result = runTest("useHeldStreamRead", useHeldStreamRead)) {
    return result;
  }

  if (auto result = runTest("useNonblockingStream", useNonblockingStream)) {
    return result;
  }

  if (auto result = runTest("useVulkan", useVulkan)) {
    return result;
  }

  if (auto result = runTest("GPU devices", [] {
        return desktop::testGpuDevices(bootOption("graphics", "auto") == "vulkan");
      })) {
    return result;
  }

  if (auto result = runTest("GPU threads", [] {
        return desktop::testGpuThreads(bootOption("graphics", "auto") == "vulkan");
      })) {
    return result;
  }

  if (auto result = runTest("Graphite", [] { return desktop::testGraphite(hasVulkanDevice()); })) {
    return result;
  }

  if (auto result = runTest("shared image", desktop::testSharedImage)) {
    return result;
  }

  if (auto result = runTest("useVulkanPresentation", useVulkanPresentation)) {
    return result;
  }
  if (auto result = runTest("useGraphitePresentation", useGraphitePresentation)) {
    return result;
  }
  if (auto result = runTest("useVulkanWindow", useVulkanWindow)) {
    return result;
  }
  if (auto result = runTest("amdgpu presentation", presentOnAmdGpu)) {
    return result;
  }
  if (auto result = runTest("amdgpu native context", desktop::testAmdGpuNative)) {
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

  if (auto result = runTest("usePosixAdditions", usePosixAdditions)) {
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

  if (auto result = runTest("useUserFonts", useUserFonts)) {
    return result;
  }

  if (auto result = runTest("useWallpaper", useWallpaper)) {
    return result;
  }

  if (auto result = runTest("useBundles", useBundles)) {
    return result;
  }

  if (auto result = runTest("useJq", useJq)) {
    return result;
  }

  if (auto result = runTest("useSqlite", useSqlite)) {
    return result;
  }

  if (auto result = runTest("usePython", usePython)) {
    return result;
  }

  if (auto result = runTest("useInputRedirection", useInputRedirection)) {
    return result;
  }

  if (auto result = runTest("useTerminalInput", useTerminalInput)) {
    return result;
  }

  if (auto result = runTest("useTerminalModes", useTerminalModes)) {
    return result;
  }

  if (auto result = runTest("useTerminalEscapes", useTerminalEscapes)) {
    return result;
  }

  if (auto result = runTest("useLogging", useLogging)) {
    return result;
  }

  if (auto result = runTest("changeLogLevels", changeLogLevels)) {
    return result;
  }

  if (auto result = runTest("logview", useLogview)) {
    return result;
  }

  if (auto result = runTest("loglevel", useLoglevel)) {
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

  if (auto result = runTest("RPC benchmark", benchmarkRpc)) {
    return result;
  }

  if (auto result = runTest("blocking RPC", useBlockingRpc)) {
    return result;
  }

  if (auto result = runTest("descriptor benchmark", benchmarkDescriptors)) {
    return result;
  }

  if (auto result = runTest("concurrent descriptors", useConcurrentDescriptors)) {
    return result;
  }

  if (auto result = runTest("positioned transfers", usePositionedTransfers)) {
    return result;
  }

  if (auto result = runTest("useDevices", useDevices)) {
    return result;
  }

  if (auto result = runTest("firmwareFramebufferPixels", firmwareFramebufferPixels)) {
    return result;
  }

  if (auto result = runTest("useAudio", useAudio)) {
    return result;
  }

  // OpenBSD's 802.11 stack and the layer under it; see drivers/wireless.md.
  if (auto result = runTest("useOpenBsdLayer", [] { return runProgram("OpenBsdLayerTest", 0); })) {
    return result;
  }

  if (auto result = runTest("useWireless", useWireless)) {
    return result;
  }

  if (auto result = runTest("useWirelessService", useWirelessService)) {
    return result;
  }

  if (auto result = runTest("useEthernet", useEthernet)) {
    return result;
  }

  if (auto result = runTest("useNetwork", useNetwork)) {
    return result;
  }

  if (auto result = runTest("useNetworkUtilities", useNetworkUtilities)) {
    return result;
  }

  if (auto result = runTest("useSockets", useSockets)) {
    return result;
  }

  if (auto result = runTest("useNameResolution", useNameResolution)) {
    return result;
  }

  if (auto result = runTest("useExecutorQueue", useExecutorQueue)) {
    return result;
  }

  if (auto result = runTest("useExecutorThreads", useExecutorThreads)) {
    return result;
  }

  if (auto result = runTest("useClock", useClock)) {
    return result;
  }

  if (auto result = runTest("useTimeZones", useTimeZones)) {
    return result;
  }

  if (auto result = runTest("useUnicodeLocale", useUnicodeLocale)) {
    return result;
  }

  if (auto result = runTest("useTextLibraries", useTextLibraries)) {
    return result;
  }

  if (auto result = runTest("useOpenSsl", useOpenSsl)) {
    return result;
  }

  if (auto result = runTest("useOpenSslProgram", useOpenSslProgram)) {
    return result;
  }

  if (auto result = runTest("useCurl", useCurl)) {
    return result;
  }
  if (auto result = runTest("useSsh", useSsh)) {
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

  if (auto result = runTest("hideTabs", hideTabs)) {
    return result;
  }

  if (auto result = runTest("useClipboard", useClipboard)) {
    return result;
  }

  if (auto result = runTest("usePopups", usePopups)) {
    return result;
  }
  if (auto result = runTest("useHud", useHud)) {
    return result;
  }
  if (auto result = runTest("useMenus", useMenus)) {
    return result;
  }
  if (auto result = runTest("useApplicationMenu", useApplicationMenu)) {
    return result;
  }
  if (auto result = runTest("useDialogs", useDialogs)) {
    return result;
  }

  if (auto result = runTest("useWorkspaces", useWorkspaces)) {
    return result;
  }

  if (auto result = runTest("keepWorkspaces", keepWorkspaces)) {
    return result;
  }

  if (auto result = runTest("openPresented", openPresented)) {
    return result;
  }

  if (measuring("composition")) {
    if (auto result = runTest("measureComposition", measureComposition)) {
      return result;
    }
  }

  if (auto result = runTest("writesFatFiles", writesFatFiles)) {
    return result;
  }

  if (auto result = runTest("keepsRemovedFiles", keepsRemovedFiles)) {
    return result;
  }

  if (auto result = runTest("sharesFiles", sharesFiles)) {
    return result;
  }

  // File names in UTF-8 on each kind of volume: tmpfs, the data volume (desktopfs) and the boot
  // disk's FAT volume when there is one.
  if (auto result = runTest("useUnicodeNames", [] {
        std::vector<std::string> roots = {"/tmp", testDataRoot};
        if (auto boot = bootVolumeMount(); !boot.empty()) {
          roots.push_back(boot);
        }
        return useUnicodeNames(roots);
      })) {
    return result;
  }

  if (auto result = runTest("useVolumes", useVolumes)) {
    return result;
  }

  if (auto result = runTest("useVolumeClaim", useVolumeClaim)) {
    return result;
  }

  if (auto result = runTest("readsConcurrentFills", readsConcurrentFills)) {
    return result;
  }

  if (auto result = runTest("useFileSystem", useFileSystem)) {
    return result;
  }

  // After useFileSystem, which finds the data volume this writes its bundle to.
  if (auto result = runTest("useDeclaredUse", [] { return useDeclaredUse(testDataRoot); })) {
    return result;
  }

  if (auto result = runTest("flushesEveryVolume", flushesEveryVolume)) {
    return result;
  }

  if (auto result = runTest("refusesToEndPrograms", refusesToEndPrograms)) {
    return result;
  }

  // After the namespace, since this reaches the namespace through the C library rather than its own
  // interface.
  if (auto result = runTest("useSnapshots", useSnapshots)) {
    return result;
  }

  if (auto result = runTest("usePosixFiles", usePosixFiles)) {
    return result;
  }

  // Writing through the same descriptors.
  if (auto result = runTest("usePosixWrites", usePosixWrites)) {
    return result;
  }

  // The same calls on /tmp, which is in memory rather than on a volume.
  if (auto result = runTest("useTemporaryFiles", useTemporaryFiles)) {
    return result;
  }

  // Links made at run time, on the data volume and on /tmp.
  if (auto result = runTest("useSymbolicLinks", [] { return useSymbolicLinks(testDataRoot); })) {
    return result;
  }

  // /dev, whose names open as streams rather than files.
  if (auto result = runTest("useDevices", useDevices)) {
    return result;
  }

  if (auto result = runTest("overwritesFiles", overwritesFiles)) {
    return result;
  }

  if (auto result = runTest("writesThroughAGrownMapping", writesThroughAGrownMapping)) {
    return result;
  }

  if (auto result = runTest("overwritesOnAFullVolume", overwritesOnAFullVolume)) {
    return result;
  }

  if (auto result = runTest("discardsFreedBlocks", discardsFreedBlocks)) {
    return result;
  }

  if (auto result = runTest("namesFilesCreatedAtOnce", namesFilesCreatedAtOnce)) {
    return result;
  }

  if (auto result = runTest("keepsWritesRacingCommits", keepsWritesRacingCommits)) {
    return result;
  }

  // The descriptor table, which shell redirection uses.
  if (auto result = runTest("usePosixDescriptors", usePosixDescriptors)) {
    return result;
  }

  // Signals a program raises at itself, which use the same table from inside a handler.
  if (auto result = runTest("useSignals", useSignals)) {
    return result;
  }

  if (auto result = runTest("useStandardLibrary", useStandardLibrary)) {
    return result;
  }

  if (auto result = runTest("bindEveryXhci", bindEveryXhci)) {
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

  // After the hot-plug and button tests, which use the harness's fixtures as they were plugged in,
  // and before the rest, which then run on a machine that has slept. The button has already
  // suspended it once; this checks the clocks and a disk across a second, and forces a suspend
  // where the firmware's display refuses.
  if (auto result = runTest("useSuspend", [] { return useSuspend(testDataRoot); })) {
    return result;
  }

  if (auto result = runTest("useIdleSleep", useIdleSleep)) {
    return result;
  }

  if (auto result = runTest("offersVolatileMemory", offersVolatileMemory)) {
    return result;
  }

  if (auto result = runTest("discardsPagesetPages", discardsPagesetPages)) {
    return result;
  }

  if (auto result = runTest("chargesPagesetsToTheirCreator", chargesPagesetsToTheirCreator)) {
    return result;
  }

  if (auto result = runTest("chargesPagesetsToAnotherProcess", chargesPagesetsToAnotherProcess)) {
    return result;
  }

  if (auto result = runTest("limitsKernelMemory", limitsKernelMemory)) {
    return result;
  }

  // Late, since it leaves a second copy of the system volume mounted.
  if (bootOption("installtest", "") == "boot") {
    if (auto result = runTest("installFetchedSystem", installFetchedSystem)) {
      return result;
    }
  }

  // Last, since these drop the file cache and end a process, and nothing after them should have to
  // allow for either. Neither takes memory from anything else: one simulates a shortage and the
  // other limits a process of its own.
  if (auto result = runTest("purgesVolatileUnderPressure", purgesVolatileUnderPressure)) {
    return result;
  }

  if (auto result = runTest("reportsEachPressureChangeOnce", reportsEachPressureChangeOnce)) {
    return result;
  }

  if (auto result = runTest("endsAProcessOverItsLimit", endsAProcessOverItsLimit)) {
    return result;
  }

  if (auto result = runTest("usePreparedDevices", usePreparedDevices)) {
    return result;
  }

  return finishSuite();
}

// Ends a passing run the way the command line asked: stopping the machine, or starting a shell.
static int finishSuite() {
  // Flush everything traced during the run. Kernel trace paths never flush, and a program's own
  // buffer drains only when full, so without this the last events would be lost when the machine
  // stops. In a production build a `trace` program would do this; here the suite is the only thing
  // running.
  desktop::base::traceFlush();
  desktop::base::traceFlushKernel();

  reportTestDurations();

  auto ending = endingRequested();

  // Logged before the success line, so the harness sets its expectation before that line can match.
  // A run that ends in a stop is over when the machine is gone, not when the suite passes, and only
  // the harness can see that.
  if (ending != "none") {
    desktop::base::logInfo("POWER-STOP requested");
  }

  desktop::base::logInfo("All system tests passed.");
  printf("All system tests passed.\n");

  if (ending != "none") {
    // Does not return when it works, which the harness checks.
    stopMachine(ending == "restart");
    return 1;
  }

  // Start the interactive shell.
  startShell();
  return 0;
}
