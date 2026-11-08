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
#include <kernel/pageset.h>
#include <kernel/process.h>
#include <kernel/runtime.h>
#include <kernel/syscall.h>

namespace desktop::kernel {
class Port;
}

namespace desktop::kernel::syscall {

// The part of portWait after its arguments are checked: waits up to `timeout` for packets, up to
// `requested`, and copies them and their number to the caller.
SystemCallError waitForPackets(Port &port, PortPacket *packets, size_t requested, size_t *count,
                               int64_t timeout);

// Charges `bytes` of kernel memory for an object a call just created to the calling process, before
// any handle names it. False if that would pass the caller's kernel limit: the call then returns
// kNoMemory, and dropping its reference destroys the object. The sizes are estimates: the object
// and what it allocates up front. See "Kernel memory charges" in kernel/memory/memory.md.
inline bool chargeCreated(Process &caller, Object &object, uint64_t bytes) {
  return object.kernelCharge().take(caller.addressSpace().account(), bytes);
}

// Applies pagesetCreate's options to a pageset no handle refers to yet, charges its memory to the
// creator, and installs the creator's handle, whose rights follow from the options.
//
// Throws OutOfMemoryException, which the caller sees as kNoMemory, if the object and its page
// table would pass the creator's kernel memory limit: a large pageset costs its table before any
// page is touched.
//
// `limit` removes rights the creator's handle would otherwise carry, for a pageset made from
// another the caller holds with fewer.
PagesetHandle installPageset(Process &caller, const PagesetRef &created, uint32_t options,
                             PagesetRights limit = PagesetRights::kAll | PagesetRights::kPager);
} // namespace desktop::kernel::syscall
