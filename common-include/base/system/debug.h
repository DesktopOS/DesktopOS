/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Debug port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base {

// Writes to the kernel's debug port, which is where everything the kernel emits goes and where a
// log line ends up when there is nothing better to put it on. The number of bytes written is stored
// through `written`, and can be short if only part of the buffer was mapped.
//
// This is not a program's output and is not reached by writing to a descriptor. What printf writes
// goes to a console -- a program in user space serving a Stream -- and this is the other half of
// that split: the port the system talks about itself on. See services/output.md.
//
// It stays reachable from every program rather than being gated behind a right its manifest grants,
// because the Logger is not always there to reach. The library falls back to this when it is below
// the RPC stack, when the Logger has not been started yet, and when the program links no log
// library at all -- and the Loader, which is what starts the Logger, is in all three cases at once.
SystemCall SystemCallError debugWrite(const void *buffer, size_t length, size_t *written);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
