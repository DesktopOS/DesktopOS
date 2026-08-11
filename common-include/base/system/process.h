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

// Ends the calling process with the given exit code and does not return. Every thread of it is
// terminated, not only the caller, and everything the process was holding is given back: every
// handle, every reservation, and every page of its address space.
//
// What is left is the exit code, which processWait reports for as long as a handle names the
// process. A process that nobody holds a handle to is gone entirely.
[[noreturn]] SystemCall void processExit(long code);

// The same, for a process other than the caller's, which is why it returns: the caller carries on.
// It does not wait for the process to be gone -- the threads being terminated have to run again to
// unwind whatever they are in the middle of -- so a caller that needs to know it is over follows
// this with processWait.
//
// Needs kTerminate on the handle. Terminating a process that has already ended is a success and
// does not change the code it ended with.
SystemCall SystemCallError processTerminate(ProcessHandle process, long code);

// Waits for a process to end and reports the code it ended with. `timeout` is in microseconds; zero
// asks without waiting and -1 waits indefinitely. kNotReady means the process is still running.
//
// A process that has already ended satisfies this immediately, however long ago it ended, because
// the handle is what keeps the answer available.
SystemCall SystemCallError processWait(ProcessHandle process, long timeout, long *exitCode);
} // namespace desktop::base
