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

// A handle naming the process the caller is running in, which is otherwise unnameable: every other
// way to hold one comes from having created the process, and nothing creates itself.
//
// What it is for is threadCreate, which takes the process to put a thread in and has no way to say
// "this one". A program spawning a thread of its own is the whole reason it exists.
//
// It carries every right, because a caller already running inside a process can do everything a
// handle to it permits. A fresh handle each time, closed like any other; it is not the process's
// own name for itself, and closing it does nothing to the process.
SystemCall SystemCallError processCurrent(ProcessHandle *process);

// Ends the calling process with the given exit code and does not return. Every thread of it is
// terminated, not only the caller, and everything the process was holding is given back: every
// handle, every reservation, and every page of its address space.
//
// What is left is the exit code, which processGetExitCode reports for as long as a handle names the
// process. A process that nobody holds a handle to is gone entirely.
[[noreturn]] SystemCall void processExit(long code);

// The same, for a process other than the caller's, which is why it returns: the caller carries on.
// It does not wait for the process to be gone -- the threads being terminated have to run again to
// unwind whatever they are in the middle of -- so a caller that needs to know it is over follows
// this with a binding on a port.
//
// Needs kTerminate on the handle. Terminating a process that has already ended is a success and
// does not change the code it ended with.
SystemCall SystemCallError processTerminate(ProcessHandle process, long code);

// The code a process ended with. kNotReady while it is still running.
//
// It does not wait, because waiting is not this call's to do: whether a process has ended is what
// objectWaitAsync reports, like anything else that becomes signalled, and this is how the code that
// goes with it is read afterwards. A packet carries the key its waiter chose and nothing about what
// it names, so the two are separate calls.
//
// The answer stays available for as long as a handle names the process, however long ago it ended.
//
// Reading it needs no right beyond holding a handle. Being told how something ended reveals nothing
// a caller who already names it could not learn by watching.
SystemCall SystemCallError processGetExitCode(ProcessHandle process, long *exitCode);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
