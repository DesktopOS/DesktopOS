/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop::base {

// Creates a thread of `process`, suspended. It begins at `entryPoint` in ring three, with
// `stackTop` in the stack pointer and `argument` in the first argument register, and does not run
// until threadStart. Creating it suspended is what leaves a window to prepare whatever it will
// find.
//
// The kernel allocates no stack. A thread's stack is memory in the address space like any other,
// which the caller has already placed and knows the extent of; the kernel would have to guess at
// both the size and the address.
//
// Neither address is read here, and neither has to be mapped yet -- a thread whose stack is not
// there faults in ring three, which is its own problem -- but both have to be in user space.
SystemCall SystemCallError threadCreate(ProcessHandle process, void *entryPoint, void *stackTop,
                                        void *argument, ThreadHandle *handle);

// Runs a thread created by threadCreate. A thread that has already been started is kInvalid rather
// than a silent success.
SystemCall SystemCallError threadStart(ThreadHandle thread);

// A handle naming the calling thread, which is otherwise unnameable for the reason processCurrent
// exists: a thread holds a handle to what it created, and it did not create itself.
//
// Every right, because a thread can already do to itself anything a handle to it would permit.
SystemCall SystemCallError threadCurrent(ThreadHandle *thread);

// The identifier of the thread a handle names. It is unique among the threads that exist at any
// one moment; a number belonging to a thread that has ended may be given to a later one, so it
// names a thread rather than outliving it.
//
// Reading it needs no right beyond holding the handle, for the reason processGetExitCode needs
// none: which thread something is reveals nothing to a caller that already names it.
//
// The C library keeps this in each thread's control block and compares it to decide which thread
// holds a lock, which is the only thing in user space that reads it today.
SystemCall SystemCallError threadGetId(ThreadHandle thread, uint64_t *id);

// Destroys the calling thread. Takes an exit code and does not return.
[[noreturn]] SystemCall void exitThread(long code);

// Sets the calling thread's thread pointer, which on x86_64 is the base of fs. Takes the address
// the thread control block sits at. It is read back through fs-relative addressing by every
// thread-local access the C library makes.
SystemCall SystemCallError setThreadPointer(void *address);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
