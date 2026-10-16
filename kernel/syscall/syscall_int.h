/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System call support (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <kernel/address_space.h>
#include <kernel/debug.h>
#include <kernel/handle_table.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/runtime.h>
#include <kernel/syscall.h>

namespace desktop::kernel::syscall {

// Charges `bytes` of kernel memory for an object a call just created to the calling process, before
// any handle names it. False if that would pass the caller's kernel limit: the call then returns
// kNoMemory, and dropping its reference destroys the object. The sizes are estimates: the object
// and what it allocates up front. See "Kernel memory charges" in kernel/memory/memory.md.
inline bool chargeCreated(Process &caller, Object &object, uint64_t bytes) {
  return object.kernelCharge().take(caller.addressSpace().account(), bytes);
}
} // namespace desktop::kernel::syscall
