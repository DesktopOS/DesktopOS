/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Copying out of mapped files
 *   Desktop Base Library
 **********************************************************/
#include <base/log.h>
#include <base/mapped.h>
#include <base/system/exception.h>
#include <stdint.h>

namespace {
constexpr size_t kPageSize = 4096;

// What the copy returns: zeroes, or what the kernel put in the two registers a structure this size
// is returned in.
struct CopyFault {
  long error;
  uintptr_t address;
};
} // namespace

// Both in arch/<architecture>/copy.S. The recovery follows the copy, and so ends the range the
// kernel recovers from.
extern "C" CopyFault __desktop_copyRecoverable(void *into, const void *from, size_t size,
                                               int pastCache);
extern "C" void __desktop_copyRecovery();

#if defined(__x86_64__)
// Whether a copy this large goes past the cache, as memcpy decides it. In arch/x86_64/memcpy.cpp.
extern "C" bool __desktop_copiesPastCache(size_t size);
#endif

// Before the program runs, since a copy that fails has no later chance to.
[[gnu::constructor]] static void recoverCopies() {
  auto error =
      desktop::base::exceptionSetRecovery(reinterpret_cast<const void *>(__desktop_copyRecoverable),
                                          reinterpret_cast<const void *>(__desktop_copyRecovery),
                                          reinterpret_cast<const void *>(__desktop_copyRecovery));
  if (error != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Reads that fail will end this program: %ld.",
                            static_cast<long>(error));
  }
}

long __desktop_copyMapped(void *into, const void *from, size_t size, size_t *copied) {
  using desktop::SystemCallError;

#if defined(__x86_64__)
  auto pastCache = __desktop_copiesPastCache(size);
#else
  auto pastCache = false;
#endif
  auto fault = __desktop_copyRecoverable(into, from, size, pastCache);
  if (!fault.error) [[likely]] {
    *copied = size;
    return 0;
  }

  auto target = reinterpret_cast<uintptr_t>(into);
  auto source = reinterpret_cast<uintptr_t>(from);
  auto inTarget = [target, size](uintptr_t address) { return address - target < size; };

  // The copy goes neither straight through nor a page at a time, so all it says of the pages before
  // the one that failed is that some may have been copied. Copied again in order, up to that page
  // or the first other that fails, so that no more than two are waited for.
  size_t done = 0;
  if (!inTarget(fault.address)) {
    auto stop = fault.address & ~uintptr_t{kPageSize - 1};
    while (source + done < stop) {
      auto at = source + done;
      auto next = (at | (kPageSize - 1)) + 1;
      auto piece = (next < stop ? next : stop) - at;
      auto again = __desktop_copyRecoverable(static_cast<uint8_t *>(into) + done,
                                             static_cast<const uint8_t *>(from) + done, piece, 0);
      if (again.error) {
        fault = again;
        break;
      }
      done += piece;
    }
  }

  *copied = done;
  return inTarget(fault.address) ? static_cast<long>(SystemCallError::kFault) : fault.error;
}
