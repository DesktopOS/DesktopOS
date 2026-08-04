/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call support (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <cstdint>
#include <desktop/memory.h>
#include <exception>
#include <internal/memory.h>

namespace desktop::kernel::syscall {

// The handle table slot a handle names, or zero if the value cannot name one.
//
// A handle occupies thirty-two bits of the register it arrives in, so the truncation belongs here,
// once the bits that made a wide value invalid have been refused rather than discarded. Zero is
// never a slot a handle names, which is what lets one result say both things.
inline handle slotOf(Handle value) {
  auto raw = static_cast<uint64_t>(value);
  if (!value.isValid() || (raw > UINT32_MAX)) {
    return 0;
  }

  return static_cast<handle>(raw);
}

// Whether a whole out parameter is in user space and mapped, both pages of it when it straddles a
// boundary. copyToUserAddressSpace asserts on an unmapped page rather than reporting one, so this
// has to be asked before a call does the work whose result it is going to report.
template <typename T> bool isWritable(physaddr_t root, T *address) {
  return isUserRange(address, sizeof(*address)) && userPhysicalAddress(root, address) &&
         userPhysicalAddress(root, addPtr(address, sizeof(*address) - 1));
}

// The error a call reports for an exception that reached the dispatcher's barrier. Every handler
// sits behind that barrier, which is what lets one throw the way the rest of the kernel does
// instead of translating a failure at every site that can produce one.
//
// Anything it does not recognise is kUnexpected. That is a diagnosis rather than a code with a
// meaning: an exception type the kernel throws and this does not name is a gap here, not a
// condition user mode can do anything about.
SystemCallError errorOf(const std::exception &e);
} // namespace desktop::kernel::syscall
