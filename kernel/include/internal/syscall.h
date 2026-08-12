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
#include <internal/address_space.h>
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

// Whether a whole out parameter is in user space, writable, and mapped -- every page of it, not
// only the one it starts in. copyToUserAddressSpace asserts on an unmapped page rather than
// reporting one, so this has to be asked before a call does the work whose result it is going to
// report.
//
// It produces a page a reservation promised as it goes. A system call reaching user memory through
// the direct map never touches it, so the fault the process would have taken has to be taken here
// instead, and a page it has not written to yet is not a bad pointer.
//
// The address space rather than its root, because producing a page needs the object. It takes a
// lock, so a handler asks this before it takes one of its own: the kernel's locks do not recurse.
template <typename T> bool isWritable(AddressSpace &space, T *address) {
  return space.touch(address, sizeof(*address), true);
}

// The same for a buffer a call writes, whose length is the caller's rather than its type's. The
// template above cannot describe one: sizeof(*address) is not a question a void pointer answers.
inline bool isWritable(AddressSpace &space, void *address, size_t length) {
  return space.touch(address, length, true);
}

// The same for a buffer a call reads. Whether the range is in user space is part of the question,
// so a handler that asks this does not have to ask isUserRange as well.
inline bool isReadable(AddressSpace &space, const void *address, size_t length) {
  return space.touch(address, length, false);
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
