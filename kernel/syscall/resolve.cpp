/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Handle resolution
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

// Converts handle arguments to objects. Reserved values are resolved here and nowhere else, so
// handlers treat them like any other handle.
namespace desktop::kernel::syscall {
namespace {

// Compares reserved handles as numbers, since they are different types and handle comparison
// deliberately refuses to mix types.
bool is(Handle value, Handle reserved) {
  return static_cast<uint64_t>(value) == static_cast<uint64_t>(reserved);
}
} // namespace

bool isReserved(Handle value) {
  return is(value, kCurrentProcess) || is(value, kCurrentThread) || is(value, kCurrentAddressSpace);
}

ProcessRef resolve(Process &caller, ProcessHandle value, ProcessRights &rights) {
  if (value == kCurrentProcess) {
    rights = ProcessRights::kAll;
    return ProcessRef(&caller);
  }

  auto slot = slotOf(value);
  if (!slot) {
    rights = ProcessRights::kNone;
    return ProcessRef();
  }

  return caller.handles().lookup<Process>(slot, rights);
}

ThreadRef resolve(Process &caller, ThreadHandle value, ThreadRights &rights) {
  // The one reserved handle whose meaning differs per thread, which no process-wide handle could
  // do.
  if (value == kCurrentThread) {
    rights = ThreadRights::kAll;
    return Thread::current();
  }

  auto slot = slotOf(value);
  if (!slot) {
    rights = ThreadRights::kNone;
    return ThreadRef();
  }

  return caller.handles().lookup<Thread>(slot, rights);
}

AddressSpaceRef resolve(Process &caller, AddressSpaceHandle value, AddressSpaceRights &rights) {
  if (value == kCurrentAddressSpace) {
    rights = caller.addressSpaceRights();

    // Taking the pointer builds the reference; address spaces are reference counted like every
    // other handle target.
    return AddressSpaceRef(&caller.addressSpace());
  }

  auto slot = slotOf(value);
  if (!slot) {
    rights = AddressSpaceRights::kNone;
    return AddressSpaceRef();
  }

  return caller.handles().lookup<AddressSpace>(slot, rights);
}

ObjectRef resolveAny(Process &caller, Handle value, HandleRights &rights) {
  if (is(value, kCurrentProcess)) {
    rights = HandleRights(ProcessRights::kAll);
    return ObjectRef(&caller);
  }

  if (is(value, kCurrentThread)) {
    rights = HandleRights(ThreadRights::kAll);
    return Thread::current();
  }

  if (is(value, kCurrentAddressSpace)) {
    rights = HandleRights(caller.addressSpaceRights());
    return ObjectRef(&caller.addressSpace());
  }

  auto slot = slotOf(value);
  if (!slot) {
    rights = HandleRights();
    return ObjectRef();
  }

  return caller.handles().lookup(slot, rights);
}
} // namespace desktop::kernel::syscall
