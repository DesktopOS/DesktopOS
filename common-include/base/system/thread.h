/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/process.h>
#include <base/system/systemcall.h>
#include <stddef.h>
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

  // What threadSetName last set, terminated; empty if nothing has.
  char name[kThreadNameSize];

  // Microseconds the thread has run, as ThreadListEntry reports. Asked of the calling thread, it
  // includes the current quantum.
  uint64_t processorMicroseconds;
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

// What threadReadState and threadWriteState transfer.
enum class ThreadStateKind : uint32_t {
  // ThreadGeneralState.
  kGeneral = 0,
  // ThreadVectorState.
  kVector = 1,
  // A uint32_t: nonzero to raise kSingleStep after the thread's next instruction.
  kSingleStep = 2,
};

#if defined(__x86_64__)
// The general registers, as a stopped thread will resume with them. Writes take only the arithmetic
// flags, DF, TF, AC and ID from rflags, and need rip in user space.
struct ThreadGeneralState {
  uint64_t rax;
  uint64_t rbx;
  uint64_t rcx;
  uint64_t rdx;
  uint64_t rsi;
  uint64_t rdi;
  uint64_t rbp;
  uint64_t rsp;
  uint64_t r8;
  uint64_t r9;
  uint64_t r10;
  uint64_t r11;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;
  uint64_t rip;
  uint64_t rflags;
  // The fs base, which threadSetPointer sets.
  uint64_t threadPointer;
};

// The x87, SSE and AVX state, in the layout of FXSAVE followed by the upper halves of ymm0-15.
// Writes refuse an mxcsr with bits mxcsrMask does not allow.
struct ThreadVectorState {
  uint16_t controlWord;
  uint16_t statusWord;
  uint8_t tagWord;
  uint8_t reserved0;
  uint16_t opcode;
  uint64_t instructionPointer;
  uint64_t dataPointer;
  uint32_t mxcsr;
  uint32_t mxcsrMask;
  uint64_t st[8][2];
  uint64_t xmm[16][2];
  uint64_t ymmHigh[16][2];
};
#elif defined(__aarch64__)
// The general registers. Writes take only the NZCV bits of pstate, and need pc in user space.
struct ThreadGeneralState {
  uint64_t x[31];
  uint64_t sp;
  uint64_t pc;
  uint64_t pstate;
  // TPIDR_EL0, which threadSetPointer sets.
  uint64_t threadPointer;
};

struct ThreadVectorState {
  uint64_t q[32][2];
  uint32_t fpsr;
  uint32_t fpcr;
};
#endif
} // namespace desktop

namespace desktop::base {

// Creates a suspended thread in `process`. It will start in ring three at `entryPoint`, with
// `stackTop` as its stack pointer and `argument` in the first argument register, once threadStart
// is called. Starting suspended leaves time to prepare what it needs. A thread never started goes
// when the last handle to it closes, and a process left with no threads ends.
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
// on something instead. See kernel/scheduling.md.
SystemCall SystemCallError threadYield();

// Sets the calling thread's latency class. A value that names no ThreadLatency returns kInvalid. A
// shorter slice takes effect at its next slice; the performance state at once.
//
// Only the calling thread's: the performance state is switched on the processor running the call.
SystemCall SystemCallError threadSetLatency(ThreadLatency latency);

// Stores the calling thread's latency class in `latency`, so code that raises it for a while can
// put back what it found.
SystemCall SystemCallError threadGetLatency(ThreadLatency *latency);

// Sets a thread's priority within its process, moving it to its new level at once. Requires
// ThreadRights::kSetPriority, which kCurrentThread always has. A value that names no ThreadPriority
// returns kInvalid.
SystemCall SystemCallError threadSetPriority(ThreadHandle thread, ThreadPriority priority);

// Names a thread, for whoever lists or inspects it: threadList, objectInfo, and the reports built
// from them, such as the Loader's for a crash. `name` is `nameLength` bytes, not terminated, and
// replaces any earlier name; an empty one removes it. A control character in it is kept as '?'.
//
// kInvalid if `nameLength` is kThreadNameSize or more. Requires ThreadRights::kSetName, which
// kCurrentThread always has; pthread_setname_np is this. Names are not unique and carry no
// authority.
SystemCall SystemCallError threadSetName(ThreadHandle thread, const char *name, size_t nameLength);

// Ends the calling thread; does not return. A thread has no exit code: if it was the process's last
// thread, the process ends with code zero, so a program that wants its code reported ends with
// processExit, as the C library's exit does.
[[noreturn]] SystemCall void threadExit();

// Sets the calling thread's thread pointer (the fs base on x86_64) to the address of its thread
// control block, which the C library's thread-local accesses read through.
SystemCall SystemCallError threadSetPointer(void *address);

// Stops a thread: it runs no more ring-three instructions until every suspension of it is closed.
// Returns at once with the suspension; the thread's kSignalSuspended (object.h) says when it has
// stopped. A thread running elsewhere is interrupted, and one blocked in a call is stopped at once,
// its call continuing to wait. Needs kSuspend. See kernel/exceptions.md.
SystemCall SystemCallError threadSuspend(ThreadHandle thread, SuspendHandle *suspension);

// Copies a stopped thread's state: suspended, held in an exception, or not yet started. kNotReady
// if it is still running; wait for kSignalSuspended. kBufferTooSmall if `size` is not the size of
// the kind's structure. A thread stopped while blocked in a call reads as it entered the call, with
// the call's result once it returns. Needs kReadState.
SystemCall SystemCallError threadReadState(ThreadHandle thread, ThreadStateKind kind, void *buffer,
                                           size_t size);

// Replaces a stopped thread's state, which it resumes with. Unlike reading, needs the thread
// stopped where it will next return to ring three, so a thread stopped while blocked in a call is
// kNotReady until the call returns. kInvalid for a state the thread could not resume with (see each
// structure). Needs kWriteState.
SystemCall SystemCallError threadWriteState(ThreadHandle thread, ThreadStateKind kind,
                                            const void *buffer, size_t size);

// Loads the calling thread's general state and, unless `vector` is null, its vector state, and
// returns to ring three with them: what a C library signal handler's return does. Returns only
// with an error, kInvalid for state threadWriteState would refuse.
SystemCall SystemCallError threadContinue(const ThreadGeneralState *general,
                                          const ThreadVectorState *vector);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/thread.calls.h>
