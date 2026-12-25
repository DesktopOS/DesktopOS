/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exception system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/process.h>
#include <base/system/systemcall.h>
#include <base/system/thread.h>
#include <stddef.h>
#include <stdint.h>

// How a process, its debugger or its supervisor learns that one of its threads raised an exception,
// and decides what happens next. See kernel/exceptions.md.
namespace desktop {

// What the thread did.
enum class ExceptionType : uint32_t {
  // An access no mapping allows, or a page its pager failed (pagerError says how).
  kPageFault = 0,
  // x86_64 general protection and stack faults, including any access through a non-canonical
  // address, which gives no fault address.
  kGeneral = 1,
  // An instruction the processor does not run: x86_64 #UD; aarch64's unknown-reason and illegal
  // execution state classes.
  kUndefinedInstruction = 2,
  // int3, or brk.
  kBreakpoint = 3,
  // A single step, from the x86_64 trap flag or threadWriteState's kSingleStep.
  kSingleStep = 4,
  // A misaligned access the processor refuses: x86_64 #AC; aarch64 alignment faults and a
  // misaligned program counter or stack pointer.
  kAlignment = 5,
  // Integer division (x86_64 only: aarch64 division does not trap) or an unmasked floating point
  // exception.
  kArithmetic = 6,
  // Raised by exceptionRaise.
  kSoftware = 7,
};

enum class ExceptionAccess : uint32_t { kNone = 0, kRead = 1, kWrite = 2, kFetch = 3 };

// The body of every message on an exception channel, which carries one ExceptionHandle with it.
struct ExceptionReport {
  ExceptionType type;
  ExceptionAccess access;
  uint64_t processId;
  uint64_t threadId;

  // The program counter as the processor reports it. After int3 that is the next instruction; after
  // brk it is the brk itself, so a handler resuming past one adds four.
  uint64_t pc;

  // The address a page fault or aarch64 alignment fault touched, zero where there is none.
  uint64_t address;

  // x86_64: the vector in the high 32 bits and the error code in the low. aarch64: ESR_EL1.
  uint64_t syndrome;

  // For a page in a pager-backed pageset that its pager failed, the SystemCallError it gave;
  // success otherwise.
  int32_t pagerError;

  // kSoftware's code and data, as exceptionRaise was given them.
  uint32_t code;
  uint64_t data[2];

  // kExceptionMapped, or zero.
  uint32_t flags;
  uint32_t reserved;
};

// ExceptionReport::flags for a page fault a mapping refused (the access is one it does not allow),
// rather than one at an address nothing maps.
inline constexpr uint32_t kExceptionMapped = 1u << 0;

// The exit code an exception nobody resumed ends its process with: the signal a POSIX system raises
// for it (signalledExitCode in process.h), as the C library reports it to a sigaction handler.
// A software exception ends with the code exceptionRaise was given instead, so it has none here.
constexpr long exceptionExitCode(const ExceptionReport &report) {
  switch (report.type) {
  case ExceptionType::kPageFault:
    return signalledExitCode(report.pagerError ? kSignalNumberBus : kSignalNumberSegmentation);
  case ExceptionType::kGeneral:
    return signalledExitCode(kSignalNumberSegmentation);
  case ExceptionType::kUndefinedInstruction:
    return signalledExitCode(kSignalNumberIllegal);
  case ExceptionType::kBreakpoint:
  case ExceptionType::kSingleStep:
    return signalledExitCode(kSignalNumberTrap);
  case ExceptionType::kAlignment:
    return signalledExitCode(kSignalNumberBus);
  case ExceptionType::kArithmetic:
    return signalledExitCode(kSignalNumberArithmetic);
  case ExceptionType::kSoftware:
    break;
  }
  return -1;
}

// Who an exception is offered to, in the order they are asked. See kernel/exceptions.md.
enum class ExceptionStage : uint32_t {
  // The process's own handler, which the C library runs for sigaction.
  kProcess = 0,
  // A debugger, asked before the process and, with kExceptionSecondChance, again after it.
  kDebugger = 1,
  // The process's supervisor, asked last: the Loader for every process it starts. The process's
  // other threads are suspended while it decides.
  kSupervisor = 2,
};

// exceptionChannelCreate's option for a debugger channel: offer each exception again after the
// process has passed it.
inline constexpr uint32_t kExceptionSecondChance = 1u << 0;

enum class ExceptionResolution : uint32_t {
  // The thread continues, with whatever state threadWriteState gave it. Unchanged, it runs the
  // faulting instruction again.
  kResume = 0,
  // The next stage decides; after the last, the process ends.
  kPass = 1,
  // The process ends now.
  kTerminate = 2,
};

} // namespace desktop

namespace desktop::base {

// Creates the channel for one exception stage of `process` and returns its read end; the kernel
// holds the other. Each exception the stage is offered arrives as an ExceptionReport and an
// ExceptionHandle, and the thread stays stopped until the handle is resolved or closed.
//
// One channel per stage per process: another is kExists until the first is closed. `serving` is
// the thread that reads a kProcess channel, whose own exceptions skip that stage rather than wait
// for themselves; it must be a thread of `process`, or invalid for the other stages, else kInvalid.
// `options` is kExceptionSecondChance for a debugger, zero otherwise.
//
// kProcess and kDebugger need ProcessRights::kControl, and their exceptions carry kResume.
// kSupervisor needs kInspect, and its exceptions carry kResume only if the handle has kControl
// too.
SystemCall SystemCallError exceptionChannelCreate(ProcessHandle process, ExceptionStage stage,
                                                  uint32_t options, ThreadHandle serving,
                                                  ChannelHandle *channel);

// A handle to the thread that raised the exception, stopped while the exception is held: kObserve
// and kReadState, and kSuspend and kWriteState as well if the exception has kResume.
SystemCall SystemCallError exceptionThread(ExceptionHandle exception, ThreadHandle *thread);

// Decides the exception and closes the handle. kResume needs ExceptionRights::kResume. Closing the
// handle any other way, including by closing the channel with the message unread or ending the
// process holding it, is kPass. kAlready if the thread ended first, as when its process was
// terminated; the handle is closed either way.
SystemCall SystemCallError exceptionResolve(ExceptionHandle exception,
                                            ExceptionResolution resolution);

// Raises a kSoftware exception on the calling thread with `code` and the two words at `data` (which
// may be null for zeros). Returns kSuccess if a handler resumes it; otherwise the process ends with
// `exitCode` and this does not return.
SystemCall SystemCallError exceptionRaise(uint32_t code, const uint64_t *data, long exitCode);

// Names a routine of the calling process that recovers from a page its pager fails, so that a copy
// can report what it could not read. When a load or store in [start, end) needs such a page, no
// exception is raised, and no stage is asked: the thread goes on at `recovery` with the
// SystemCallError the pager gave in rax or x0, the address in rdx or x1, and every other register
// as the instruction found it. A fault of any other kind there is an exception as elsewhere.
//
// For the base library, which names its own copy (copyMapped in base/mapped.h) before the program
// runs. A process has one such routine for its life: kAlready once it has. kInvalid if the range is
// empty or it or `recovery` is outside user memory, or `recovery` is inside the range.
SystemCall SystemCallError exceptionSetRecovery(const void *start, const void *end,
                                                const void *recovery);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/exception.calls.h>
