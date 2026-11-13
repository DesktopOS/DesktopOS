/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System call support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <base/system/time.h>
#include <cstdint>
#include <exception>
#include <kernel/address_space.h>
#include <kernel/memory.h>
#include <kernel/object.h>
#include <kernel/process.h>

namespace desktop::kernel::syscall {

// The value a handle argument names in the caller's table, or zero for the null handle. Every bit
// of the register is the handle's: a slot and its generation, which the table checks.
inline handle slotOf(Handle value) { return static_cast<handle>(static_cast<uint64_t>(value)); }

// Whether a value is a reserved handle: kCurrentProcess, kCurrentThread or kCurrentAddressSpace.
// These refer to what the caller is running in and occupy no table slot, so there is nothing to
// close, bind or transfer.
//
// Reserved values have generation zero, but only these three are meaningful; any other value with
// generation zero refers to nothing and the table rejects it.
bool isReserved(Handle value);

// The object a handle refers to, with `rights` receiving the handle's rights.
//
// A reserved value resolves to what the caller is running in, with every right: the caller can
// already do everything a handle to it would allow. The exception is kCurrentAddressSpace, which
// has the rights the process was given (Process::addressSpaceRights), so a process makes executable
// memory only if it was granted kExecute. Anything else is looked up in the caller's table.
//
// Null if the handle refers to nothing or to an object of another type, with `rights` left as
// kNone; callers report kBadFile.
ProcessRef resolve(Process &caller, ProcessHandle value, ProcessRights &rights);
ThreadRef resolve(Process &caller, ThreadHandle value, ThreadRights &rights);
AddressSpaceRef resolve(Process &caller, AddressSpaceHandle value, AddressSpaceRights &rights);

// Like resolve, for callers given a handle of unknown type (handleDuplicate). The rights are
// returned untyped, as stored in the table.
ObjectRef resolveAny(Process &caller, Handle value, HandleRights &rights);

// Whether an enumeration argument names one of its values. The thunks cast whatever the register
// held to the declared type, so a handler cannot assume an enumeration parameter is one.
inline bool isCache(MemoryCache value) {
  switch (value) {
  case MemoryCache::kStrongUncacheable:
  case MemoryCache::kUncacheable:
  case MemoryCache::kWriteCombining:
  case MemoryCache::kWriteThrough:
  case MemoryCache::kWriteBack:
    return true;
  }

  return false;
}

inline bool isProtection(MemoryPermissions value) {
  switch (value) {
  case MemoryPermissions::kNoAccess:
  case MemoryPermissions::kRead:
  case MemoryPermissions::kReadWrite:
  case MemoryPermissions::kReadExecute:
  case MemoryPermissions::kReadWriteExecute:
    return true;
  }

  return false;
}

// The timeout the kernel's waits take for a call's deadline (see kDeadlineNever in
// <base/system/time.h>): -1 for kDeadlineNever, zero for a deadline already passed, and otherwise
// the microseconds left, rounded up so a wait never ends before its deadline.
//
// Taken once, as the call starts: the kernel waits time out relative to when they are armed, and
// whatever the call does before arming one only makes it later.
int64_t timeoutFor(uint64_t deadline);

// The deadline in the kernel's microseconds, rounded up so a timer never fires before it.
inline uint64_t microsecondsFor(uint64_t deadline) {
  return (deadline / 1000) + ((deadline % 1000) != 0);
}

// Reads the capacity a list call was given through its in/out count (see systemcall.h): kFault if
// the count cannot be read and written, kInvalid for zero, and a capacity above `limit` taken as
// `limit`.
SystemCallError readCapacity(AddressSpace &space, size_t *count, size_t limit, size_t &capacity);

// Whether a call could write an output parameter now, producing its pages as needed. For a call
// whose side effects cannot be undone once it has a result to report: checking first lets it fail
// with kFault before them. Safety does not rest on this, since AddressSpace::copyIn checks again as
// it copies; a mapping changed in between fails the copy instead. Call before taking handler
// locks.
template <typename T> bool isWritable(AddressSpace &space, T *address) {
  return space.touch(address, sizeof(*address), true);
}

// Like isWritable, for a buffer whose length comes from the caller rather than its type.
inline bool isWritable(AddressSpace &space, void *address, size_t length) {
  return space.touch(address, length, true);
}

// Like isWritable, for a buffer the call reads later rather than at once. A buffer read straight
// away needs only AddressSpace::copyOut, which makes the same checks.
inline bool isReadable(AddressSpace &space, const void *address, size_t length) {
  return space.touch(address, length, false);
}

// The error reported for an exception that reached the dispatcher. Every handler runs behind that
// catch, so handlers can throw like the rest of the kernel instead of translating failures at each
// site.
//
// Unrecognized exceptions map to kUnexpected. That indicates a gap here, not a condition user mode
// can act on.
SystemCallError errorOf(const std::exception &e);
} // namespace desktop::kernel::syscall
