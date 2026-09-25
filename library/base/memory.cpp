/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// Default reservation for libc allocations. Programs can reserve additional VMARs directly.
constexpr size_t kProcessVmarSize = 0x10000000000;

// The reservation, or zero before one exists. Written once by whichever caller wins the exchange
// below and read without a lock, which is why it holds the raw handle value rather than a
// VmarHandle.
uint64_t ProcessVmarValue;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

SystemCallError reserve(VmarHandle *vmar) {
  if (auto existing = __atomic_load_n(&ProcessVmarValue, __ATOMIC_ACQUIRE)) {
    *vmar = VmarHandle(existing);
    return SystemCallError::kSuccess;
  }

  // Zero: start is both the requested and the returned address, and this reservation can go
  // anywhere with room for a terabyte.
  uintptr_t start = 0;
  VmarHandle reserved;
  auto result = vmarReserve(kCurrentAddressSpace, kProcessVmarSize, &start, &reserved);
  if (failed(result)) {
    return result;
  }

  uint64_t expected = 0;
  if (__atomic_compare_exchange_n(&ProcessVmarValue, &expected, static_cast<uint64_t>(reserved),
                                  false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    *vmar = reserved;
    return SystemCallError::kSuccess;
  }

  // Another thread won, and its reservation is the one the process uses. This one must be released,
  // or a terabyte of address space would be left unreachable and never closed.
  handleClose(reserved);
  *vmar = VmarHandle(expected);
  return SystemCallError::kSuccess;
}
} // namespace

long __desktop_processVmar(void *vmar) {
  return static_cast<long>(reserve(static_cast<VmarHandle *>(vmar)));
}
