/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base {

// Creates a process with nothing in it: an address space with no image, no stack and no threads,
// and a handle table of its own. Everything a process needs in order to run goes in afterwards,
// through the address space handle and through threadCreate, so that loading a program is a program
// rather than part of the kernel.
//
// `name` is what the process is called in diagnostics. It is not a path, it does not have to be
// unique, and it is not null terminated: `nameLength` says how long it is.
//
// Both handles come back from the one call because a process cannot be built without its address
// space, so there is no useful moment between having one and having the other.
SystemCall SystemCallError processCreate(const char *name, size_t nameLength,
                                         ProcessHandle *process, AddressSpaceHandle *addressSpace);
} // namespace desktop::base
