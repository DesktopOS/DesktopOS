/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory
 *   Desktop Base Library
 **********************************************************/
#include <base/memory.h>
#include <base/system/handle.h>
#include <base/system/vmar.h>

namespace {
using namespace desktop;
using namespace desktop::base;

// A process-wide reservation, created on first use. The label names it in the kernel's fault
// reports; see library/loader.md.
struct Reservation {
  // The handle, or zero before one exists. Written once by whichever caller wins the exchange below
  // and read without a lock, which is why it holds the raw handle value rather than a VmarHandle.
  uint64_t value;

  size_t size;
  const char *label;
};

// Default reservation for libc allocations. Programs can reserve additional VMARs directly.
Reservation Heap = {0, 0x10000000000, "heap"};

// Every thread stack but the first, which the Loader places. Apart from the heap so a fault in one
// says so: a fault in its guard pages is a stack overflow. 64 GB is 32,768 default stacks, and
// stacks are never released (mlibc does not free them), so a process making more fails to.
Reservation Stacks = {0, 0x1000000000, "thread-stacks"};

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

SystemCallError reserve(Reservation &reservation, VmarHandle *vmar) {
  if (auto existing = __atomic_load_n(&reservation.value, __ATOMIC_ACQUIRE)) {
    *vmar = VmarHandle(existing);
    return SystemCallError::kSuccess;
  }

  // Zero: start is both the requested and the returned address, and this reservation can go
  // anywhere with room for it.
  uintptr_t start = 0;
  VmarHandle reserved;
  auto result = vmarReserve(kCurrentAddressSpace, reservation.size, 0, &start, &reserved);
  if (failed(result)) {
    return result;
  }

  uint64_t expected = 0;
  if (__atomic_compare_exchange_n(&reservation.value, &expected, static_cast<uint64_t>(reserved),
                                  false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    // Only a label, so a failure costs a less useful fault report and nothing else.
    size_t length = 0;
    while (reservation.label[length]) {
      ++length;
    }
    vmarLabel(reserved, reservation.label, length, start);

    *vmar = reserved;
    return SystemCallError::kSuccess;
  }

  // Another thread won, and its reservation is the one the process uses. This one must be released,
  // or its addresses would be left unreachable and never closed.
  handleClose(reserved);
  *vmar = VmarHandle(expected);
  return SystemCallError::kSuccess;
}
} // namespace

long __desktop_processVmar(void *vmar) {
  return static_cast<long>(reserve(Heap, static_cast<VmarHandle *>(vmar)));
}

long __desktop_stackVmar(void *vmar) {
  return static_cast<long>(reserve(Stacks, static_cast<VmarHandle *>(vmar)));
}
