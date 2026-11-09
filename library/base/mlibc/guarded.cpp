/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GWP-ASan's platform layer
 *   Desktop Base Library
 *
 *   See library/guarded-allocation.md.
 **********************************************************/
#include "guarded.h"

#include <base/guardedheap.h>
#include <base/memory.h>
#include <base/system/time.h>
#include <base/system/vmar.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gwp_asan/common.h"
#include "gwp_asan/options.h"
#include "gwp_asan/platform_specific/guarded_pool_allocator_tls.h"
#include "gwp_asan/utilities.h"
#include <mlibc/tid.hpp>

namespace desktop::base {
gwp_asan::GuardedPoolAllocator GuardedHeap;
bool GuardedHeapStarted = false;

namespace {
constexpr size_t kPageSize = 0x1000;

// The reservation sampled allocations are placed in, whose first page is a GuardedHeapHeader. A
// slot's memory exists only while it is allocated; every other address in the reservation faults.
VmarHandle Reservation;
GuardedHeapHeader *Header;

// The longest a frame record can be from the one before it, as the crash reporter's own walk
// assumes.
constexpr uintptr_t kMaxFrameStep = 1 << 20;

// The return addresses of the calling code, from its chain of frame records, which every function
// in the system keeps (library/trace.md#frame-records).
//
// The chain ends in zero: a new thread and _start clear the frame pointer before calling anything.
// Hand-written assembly that uses it as a general register never calls the allocator.
size_t frameRecordBacktrace(uintptr_t *frames, size_t room) {
  auto *record = static_cast<uintptr_t *>(__builtin_frame_address(0));
  size_t count = 0;

  while (record && (count < room)) {
    auto returnAddress = record[1];
    if (!returnAddress) {
      break;
    }
    frames[count++] = returnAddress;

    auto *next = reinterpret_cast<uintptr_t *>(record[0]);
    if ((next <= record) ||
        (reinterpret_cast<uintptr_t>(next) - reinterpret_cast<uintptr_t>(record) > kMaxFrameStep)) {
      break;
    }
    record = next;
  }

  return count;
}

// Applies GWP_ASAN_OPTIONS, which has the form of GWP-ASan's own, "Name=value:Name=value", for the
// few names it makes sense to change here. Nothing else in the C library is usable this early: its
// strtol, which upstream's parser uses, needs the locale a constructor sets up.
void applyOptions(const char *text, gwp_asan::options::Options &options) {
  while (text && *text) {
    auto *end = strchr(text, ':');
    auto *equals = strchr(text, '=');
    auto length = end ? static_cast<size_t>(end - text) : strlen(text);
    if (equals && (static_cast<size_t>(equals - text) < length)) {
      auto nameLength = static_cast<size_t>(equals - text);
      auto *value = equals + 1;
      int number = 0;
      for (auto *digit = value; (digit < text + length) && (*digit >= '0') && (*digit <= '9');
           ++digit) {
        number = number * 10 + (*digit - '0');
      }

      if ((nameLength == 7) && !strncmp(text, "Enabled", nameLength)) {
        options.Enabled = (number != 0) || !strncmp(value, "true", 4);
      } else if ((nameLength == 10) && !strncmp(text, "SampleRate", nameLength)) {
        options.SampleRate = number;
      } else if ((nameLength == 26) && !strncmp(text, "MaxSimultaneousAllocations", nameLength)) {
        options.MaxSimultaneousAllocations = number;
      }
    }

    text = end ? end + 1 : nullptr;
  }
}
} // namespace
} // namespace desktop::base

namespace gwp_asan {

uint64_t getThreadID() { return static_cast<uint64_t>(mlibc::this_tid()); }

void die(const char *message) {
  write(STDERR_FILENO, message, strlen(message));
  __builtin_trap();
}

void dieWithErrorCode(const char *message, int64_t code) {
  char line[160];
  snprintf(line, sizeof(line), "%s (error %" PRId64 ")\n", message, code);
  die(line);
}

// A fresh seed per process. Ordering between processes never matters, only that one process's
// samples do not repeat another's.
void GuardedPoolAllocator::initPRNG() {
  uint64_t nanoseconds = 0;
  desktop::base::clockGet(desktop::Clock::kMonotonic, &nanoseconds);
  getThreadLocals()->RandomState = static_cast<uint32_t>(nanoseconds ^ getThreadID());
}

// Metadata, from the heap's own reservation, zeroed like any other.
void *GuardedPoolAllocator::map(size_t size, const char *) const {
  uintptr_t start = 0;
  auto status = desktop::base::allocate(0, size, desktop::MemoryPermissions::kReadWrite, &start);
  checkWithErrorCode(status == desktop::SystemCallError::kSuccess,
                     "Failed to map guarded allocation metadata", static_cast<int64_t>(status));
  return reinterpret_cast<void *>(start);
}

void GuardedPoolAllocator::unmap(void *pointer, size_t size) const {
  desktop::base::release(reinterpret_cast<uintptr_t>(pointer), size);
}

void *GuardedPoolAllocator::reserveGuardedPool(size_t size) {
  using namespace desktop;

  uintptr_t start = 0;
  auto status = base::vmarReserve(kCurrentAddressSpace, size + base::kPageSize, 0, &start,
                                  &base::Reservation);
  checkWithErrorCode(status == SystemCallError::kSuccess, "Failed to reserve the guarded pool",
                     static_cast<int64_t>(status));

  // Only a label: a failure costs a less useful fault report and nothing else.
  base::vmarLabel(base::Reservation, kGuardedHeapLabel, sizeof(kGuardedHeapLabel) - 1, start);

  uintptr_t header = 0;
  status = base::vmarAlloc(base::Reservation, start, base::kPageSize, MemoryPermissions::kReadWrite,
                           &header);
  checkWithErrorCode(status == SystemCallError::kSuccess, "Failed to map the guarded pool's header",
                     static_cast<int64_t>(status));
  base::Header = reinterpret_cast<GuardedHeapHeader *>(header);

  return reinterpret_cast<void *>(start + base::kPageSize);
}

// Only tests take allocators apart, and none of ours does.
void GuardedPoolAllocator::unreserveGuardedPool() {}

void GuardedPoolAllocator::allocateInGuardedPool(void *pointer, size_t size) const {
  using namespace desktop;

  uintptr_t start = 0;
  auto status = base::vmarAlloc(base::Reservation, reinterpret_cast<uintptr_t>(pointer), size,
                                MemoryPermissions::kReadWrite, &start);
  checkWithErrorCode(status == SystemCallError::kSuccess, "Failed to map a guarded allocation",
                     static_cast<int64_t>(status));
}

void GuardedPoolAllocator::deallocateInGuardedPool(void *pointer, size_t size) const {
  using namespace desktop;

  auto status = base::vmarFree(base::Reservation, reinterpret_cast<uintptr_t>(pointer), size);
  checkWithErrorCode(status == SystemCallError::kSuccess, "Failed to release a guarded allocation",
                     static_cast<int64_t>(status));
}

size_t GuardedPoolAllocator::getPlatformPageSize() { return desktop::base::kPageSize; }

// There is no fork; see kernel/exceptions.md.
void GuardedPoolAllocator::installAtFork() {}
} // namespace gwp_asan

extern "C" void __desktop_guardedHeapStart(char **environment) {
  using namespace desktop::base;

  const char *requested = nullptr;
  if (environment) {
    constexpr char kName[] = "GWP_ASAN_OPTIONS=";
    for (auto **variable = environment; *variable; ++variable) {
      if (!strncmp(*variable, kName, sizeof(kName) - 1)) {
        requested = *variable + sizeof(kName) - 1;
        break;
      }
    }
  }

  gwp_asan::options::Options options;
  options.setDefaults();
  applyOptions(requested, options);
  options.Backtrace = frameRecordBacktrace;

  // Neither applies: there is no fork, and a fault goes to the crash reporter rather than a
  // handler in the process.
  options.InstallForkHandlers = false;
  options.InstallSignalHandlers = false;

  GuardedHeap.init(options);
  if (!options.Enabled || !Header) {
    return;
  }

  // What the crash reporter reads; see GuardedHeapHeader. Written after everything it describes.
  *Header = desktop::GuardedHeapHeader{
      desktop::GuardedHeapHeader::kMagic,
      reinterpret_cast<uint64_t>(GuardedHeap.getAllocatorState()),
      reinterpret_cast<uint64_t>(GuardedHeap.getMetadataRegion()),
      static_cast<uint64_t>(options.MaxSimultaneousAllocations),
  };

  GuardedHeapStarted = true;
}
