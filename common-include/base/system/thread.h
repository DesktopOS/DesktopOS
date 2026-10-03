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

// Creates a suspended thread in `process`. It will start in ring three at `entryPoint`, with
// `stackTop` as its stack pointer and `argument` in the first argument register, once threadStart
// is called. Starting suspended leaves time to prepare what it needs.
//
// The kernel allocates no stack: the caller has already placed the stack in the address space and
// knows its address and size.
//
// Neither address is read here or needs to be mapped yet (a missing stack faults in ring three, the
// thread's own problem), but both must be in user space.
SystemCall SystemCallError threadCreate(ProcessHandle process, void *entryPoint, void *stackTop,
                                        void *argument, ThreadHandle *handle);

// Starts a thread created by threadCreate. Starting one already started returns kInvalid.
SystemCall SystemCallError threadStart(ThreadHandle thread);

// Yields by waiting on the calling thread's timer for a one-microsecond relative deadline. Returns
// once the wait ends and the caller is scheduled again.
SystemCall SystemCallError threadYield();

// The thread's ID. Unique among existing threads; an exited thread's ID may be reused.
//
// Needs no right beyond the handle, as with processGetExitCode.
//
// The C library stores this in each thread's control block to identify lock owners. Native tracing
// also reads it to identify the thread emitting a trace.
SystemCall SystemCallError threadGetId(ThreadHandle thread, uint64_t *id);

// How soon a thread wants a processor once it is ready, and how fast it runs there. See
// kernel/scheduling.md and kernel/performance.md.
enum ThreadLatency {
  // Short slices, and the fastest performance state allowed while it runs: for a thread whose
  // work has a deadline a person sees, such as drawing the next frame.
  kThreadLatencyInteractive = 0,
  // What every thread starts with.
  kThreadLatencyNormal = 1,
  // Long slices, for throughput work nobody is waiting on.
  kThreadLatencyBackground = 2,
};

// Sets the calling thread's latency class. Anything but a ThreadLatency returns kInvalid. A shorter
// slice takes effect at its next slice; the performance state at once.
SystemCall SystemCallError threadSetLatency(long latency);

// Ends the calling thread with an exit code; does not return.
[[noreturn]] SystemCall void exitThread(long code);

// Sets the calling thread's thread pointer (the fs base on x86_64) to the address of its thread
// control block, which the C library's thread-local accesses read through.
SystemCall SystemCallError setThreadPointer(void *address);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
