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

// In desktop rather than desktop::base, as the handle types are: the generated kernel handlers in
// desktop::kernel::syscall would not find names in desktop::base.
namespace desktop {

// What objectInfo reports about a thread beyond what every object has. The thread's own ID is the
// object ID; see objectInfo in object.h.
//
// The C library keeps its own thread's ID in the thread control block to identify lock owners, and
// native tracing reads it to say which thread emitted a trace.
struct ThreadInfo {
  // The ID of the process the thread belongs to, which never changes.
  uint64_t processId;
};

// How soon a thread wants a processor once it is ready, and how fast it runs there. See
// kernel/scheduling.md and kernel/performance.md.
enum class ThreadLatency : uint32_t {
  // Short slices, and the fastest performance state allowed while it runs: for a thread whose
  // work has a deadline a person sees, such as drawing the next frame.
  kInteractive = 0,
  // What every thread starts with.
  kNormal = 1,
  // Long slices, for throughput work nobody is waiting on.
  kBackground = 2,
};

// A thread's priority relative to its process's level, which is the highest a thread can be: the
// process's priority is what authority granted, so a thread can only move below it. See "Priority"
// in kernel/scheduling.md.
enum class ThreadPriority : uint32_t {
  // The process's level. What every thread starts at.
  kNormal = 0,
  // Three levels below the process.
  kLow = 1,
  // Eight levels below the process, which is level zero from any process priority.
  kIdle = 2,
};
} // namespace desktop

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

// Gives the rest of the calling thread's slice to other threads at its priority, as sched_yield
// does, and returns once it runs again; at once if no such thread is waiting. Threads at a lower
// priority are not given the processor, so a thread waiting for one to make progress should block
// on something instead. See kernel/scheduling-design.md.
SystemCall SystemCallError threadYield();

// Sets the calling thread's latency class. A value that names no ThreadLatency returns kInvalid. A
// shorter slice takes effect at its next slice; the performance state at once.
//
// Only the calling thread's: the performance state is switched on the processor running the call.
SystemCall SystemCallError threadSetLatency(ThreadLatency latency);

// Sets a thread's priority within its process, moving it to its new level at once. Requires
// ThreadRights::kSetPriority, which kCurrentThread always has. A value that names no ThreadPriority
// returns kInvalid.
SystemCall SystemCallError threadSetPriority(ThreadHandle thread, ThreadPriority priority);

// Ends the calling thread; does not return. A thread has no exit code: if it was the process's last
// thread, the process ends with code zero, so a program that wants its code reported ends with
// processExit, as the C library's exit does.
[[noreturn]] SystemCall void threadExit();

// Sets the calling thread's thread pointer (the fs base on x86_64) to the address of its thread
// control block, which the C library's thread-local accesses read through.
SystemCall SystemCallError threadSetPointer(void *address);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/thread.calls.h>
