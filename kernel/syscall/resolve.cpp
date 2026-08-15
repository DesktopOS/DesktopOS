/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle resolution
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

// Where a handle argument becomes an object. The reserved values are answered here and nowhere
// else, so a handler reads one the same way it reads any other handle and the three special cases
// are written once.
namespace desktop::kernel::syscall {
namespace {

// The reserved handles compared as numbers, because each of them is a different kind and the
// comparison operator on handles deliberately refuses to mix two.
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
  // The one reserved handle that answers differently in each thread, which is what no handle held
  // in a process-wide place could have done.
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
    rights = AddressSpaceRights::kAll;

    // Taking the address of the reference is what builds a reference to it. An address space is
    // refcounted like everything else a handle can name, so a pointer is a whole one.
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
    rights = HandleRights(AddressSpaceRights::kAll);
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
