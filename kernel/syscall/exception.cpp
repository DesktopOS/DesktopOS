/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exception, suspension and inspection system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <algorithm>
#include <cstring>
#include <kernel/channel.h>
#include <kernel/exception.h>
#include <memory>

// The kernel side of common-include/base/system/exception.h, and of the thread state, suspension
// and inspection calls in thread.h and process.h. See kernel/exceptions.md.
namespace desktop::kernel::syscall {
namespace {

// The thread rights a holder of a process handle without kControl may have to one of its threads:
// enough to stop it and read it, not to change what it runs.
constexpr auto kInspectThreadRights = ThreadRights::kDuplicate | ThreadRights::kTransfer |
                                      ThreadRights::kObserve | ThreadRights::kSuspend |
                                      ThreadRights::kReadState;

// The size of the structure a thread state kind transfers, or zero for no such kind.
size_t stateSize(ThreadStateKind kind) {
  switch (kind) {
  case ThreadStateKind::kGeneral:
    return sizeof(ThreadGeneralState);
  case ThreadStateKind::kVector:
    return sizeof(ThreadVectorState);
  case ThreadStateKind::kSingleStep:
    return sizeof(uint32_t);
  }

  return 0;
}

// The largest structure a state kind transfers, for one buffer that can hold any of them.
union StateBuffer {
  ThreadGeneralState general;
  ThreadVectorState vector;
  uint32_t step;
};

SystemCallError stateError(Thread::StateResult result) {
  switch (result) {
  case Thread::StateResult::kDone:
    return SystemCallError::kSuccess;
  case Thread::StateResult::kNotStopped:
    return SystemCallError::kNotReady;
  case Thread::StateResult::kRefused:
    return SystemCallError::kInvalid;
  }

  return SystemCallError::kUnexpected;
}

// The process a handle names, with the rights it carries, refusing the kernel's: it raises no
// exceptions, and its threads and memory are not a program's to inspect.
ProcessRef resolveUserProcess(Process &caller, ProcessHandle value, ProcessRights &rights,
                              SystemCallError &error) {
  auto process = resolve(caller, value, rights);
  if (!process) {
    error = SystemCallError::kBadFile;
    return nullptr;
  }

  if (process->isSystem()) {
    error = SystemCallError::kAccessDenied;
    return nullptr;
  }

  return process;
}

// Installs a handle in the caller's table and reports its value through `out`, which the caller has
// already validated.
template <typename HandleType, typename Object, typename Rights>
void report(Process &caller, HandleType *out, const boost::intrusive_ptr<Object> &object,
            Rights rights) {
  auto value = HandleType(caller.handles().add(object, rights));
  caller.addressSpace().copyIn(out, &value, sizeof(value));
}
} // namespace

SystemCallError exceptionChannelCreate(ProcessHandle process, ExceptionStage stage,
                                       uint32_t options, ThreadHandle serving,
                                       ChannelHandle *channel) {
  auto &caller = *currentProcess();
  if (!isWritable(caller.addressSpace(), channel)) {
    return SystemCallError::kFault;
  }

  ProcessRights rights;
  auto error = SystemCallError::kSuccess;
  auto target = resolveUserProcess(caller, process, rights, error);
  if (!target) {
    return error;
  }

  // In-process handling and debugging decide whether the thread resumes, and with what state,
  // which is running code as the process. A supervisor only needs to look.
  switch (stage) {
  case ExceptionStage::kProcess:
  case ExceptionStage::kDebugger:
    if (!hasRights(rights, ProcessRights::kControl)) {
      return SystemCallError::kAccessDenied;
    }
    break;
  case ExceptionStage::kSupervisor:
    if (!hasRights(rights, ProcessRights::kInspect)) {
      return SystemCallError::kAccessDenied;
    }
    break;
  default:
    return SystemCallError::kInvalid;
  }

  if ((options & ~kExceptionSecondChance) ||
      ((options & kExceptionSecondChance) && (stage != ExceptionStage::kDebugger))) {
    return SystemCallError::kInvalid;
  }

  // Only the process stage has a serving thread, and it must be one of the process's: its own
  // exceptions skip the stage rather than wait for themselves.
  uint64_t servingThread = 0;
  if (serving.isValid()) {
    if (stage != ExceptionStage::kProcess) {
      return SystemCallError::kInvalid;
    }

    ThreadRights threadRights;
    auto thread = resolve(caller, serving, threadRights);
    if (!thread) {
      return SystemCallError::kBadFile;
    }
    if (thread->process() != target.get()) {
      return SystemCallError::kInvalid;
    }
    servingThread = thread->getId();
  }

  ChannelRef kernelEnd;
  ChannelRef readEnd;
  Channel::create(kernelEnd, readEnd);
  if (!chargeCreated(caller, *kernelEnd, 2 * sizeof(Channel) + sizeof(ChannelCore))) {
    return SystemCallError::kNoMemory;
  }

  Process::ExceptionStageRecord record;
  record.channel = kernelEnd;
  record.resumable =
      (stage != ExceptionStage::kSupervisor) || hasRights(rights, ProcessRights::kControl);
  record.secondChance = options & kExceptionSecondChance;
  record.servingThread = servingThread;
  if (!target->setExceptionStage(stage, std::move(record))) {
    return SystemCallError::kExists;
  }

  // Read-only: the kernel is the only writer. If this fails the stage's reader is gone, which
  // frees the stage again.
  report(caller, channel, readEnd,
         ChannelRights::kRead | ChannelRights::kObserve | ChannelRights::kTransfer |
             ChannelRights::kDuplicate);
  return SystemCallError::kSuccess;
}

SystemCallError exceptionThread(ExceptionHandle value, ThreadHandle *thread) {
  auto &caller = *currentProcess();
  if (!isWritable(caller.addressSpace(), thread)) {
    return SystemCallError::kFault;
  }

  auto slot = slotOf(value);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  ExceptionRights rights;
  auto exception = caller.handles().lookup<Exception>(slot, rights);
  if (!exception) {
    return SystemCallError::kBadFile;
  }

  // Changing the thread, or keeping it stopped after the exception is decided, is for a holder that
  // may resume it.
  auto threadRights = ThreadRights::kDuplicate | ThreadRights::kTransfer | ThreadRights::kObserve |
                      ThreadRights::kReadState;
  if (hasRights(rights, ExceptionRights::kResume)) {
    threadRights = threadRights | ThreadRights::kSuspend | ThreadRights::kWriteState;
  }

  report(caller, thread, ThreadRef(&exception->thread()), threadRights);
  return SystemCallError::kSuccess;
}

SystemCallError exceptionResolve(ExceptionHandle value, ExceptionResolution resolution) {
  auto &caller = *currentProcess();

  switch (resolution) {
  case ExceptionResolution::kResume:
  case ExceptionResolution::kPass:
  case ExceptionResolution::kTerminate:
    break;
  default:
    return SystemCallError::kInvalid;
  }

  auto slot = slotOf(value);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  ExceptionRights rights;
  auto exception = caller.handles().lookup<Exception>(slot, rights);
  if (!exception) {
    return SystemCallError::kBadFile;
  }

  if ((resolution == ExceptionResolution::kResume) &&
      !hasRights(rights, ExceptionRights::kResume)) {
    return SystemCallError::kAccessDenied;
  }

  // Decided before the handle closes, so closing it is not taken as a pass.
  auto decided = exception->resolve(resolution);
  caller.handles().remove(slot);
  return decided ? SystemCallError::kSuccess : SystemCallError::kAlready;
}

SystemCallError exceptionRaise(uint32_t code, const uint64_t *data, long exitCode) {
  auto &caller = *currentProcess();
  auto *thread = currentThread();

  ExceptionReport report{};
  report.type = ExceptionType::kSoftware;
  report.code = code;
  if (data && !caller.addressSpace().copyOut(report.data, data, sizeof(report.data))) {
    return SystemCallError::kFault;
  }

  ThreadGeneralState state;
  thread->readState(ThreadStateKind::kGeneral, &state);
#if defined(__x86_64__)
  report.pc = state.rip;
#elif defined(__aarch64__)
  report.pc = state.pc;
#endif
  report.syndrome = code;

  // A handler that changed the state resumes the thread with it, so this call's result must not be
  // stored over it.
  auto writes = thread->frameWrites();
  if (thread->raiseException(report)) {
    if (thread->frameWrites() != writes) {
      thread->keepReplacedFrame();
    }
    return SystemCallError::kSuccess;
  }

  char where[kVmarLabelLength + 32];
  caller.addressSpace().describe(report.pc, where, sizeof(where));
  reportPrintf("Software exception in process %llu (%s) at pc %p%s (syndrome %x)",
               static_cast<unsigned long long>(caller.getId()), caller.getImageName().c_str(),
               reinterpret_cast<void *>(report.pc), where, code);

  caller.exit(exitCode);
  terminateCurrentThread();
}

SystemCallError exceptionSetRecovery(const void *start, const void *end, const void *recovery) {
  auto from = reinterpret_cast<uintptr_t>(start);
  auto to = reinterpret_cast<uintptr_t>(end);
  auto at = reinterpret_cast<uintptr_t>(recovery);
  if ((from >= to) || !isUserRange(start, to - from) || !isUserRange(recovery, 1) ||
      ((at >= from) && (at < to))) {
    return SystemCallError::kInvalid;
  }

  return currentProcess()->setFaultRecovery(from, to, at) ? SystemCallError::kSuccess
                                                          : SystemCallError::kAlready;
}

SystemCallError threadSuspend(ThreadHandle value, SuspendHandle *suspension) {
  auto &caller = *currentProcess();
  if (!isWritable(caller.addressSpace(), suspension)) {
    return SystemCallError::kFault;
  }

  ThreadRights rights;
  auto thread = resolve(caller, value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, ThreadRights::kSuspend)) {
    return SystemCallError::kAccessDenied;
  }

  SuspensionRef created(new Suspension(thread));
  if (!chargeCreated(caller, *created, sizeof(Suspension))) {
    return SystemCallError::kNoMemory;
  }

  report(caller, suspension, created, SuspendRights::kAll);
  return SystemCallError::kSuccess;
}

SystemCallError threadReadState(ThreadHandle value, ThreadStateKind kind, void *buffer,
                                size_t size) {
  auto &caller = *currentProcess();

  auto expected = stateSize(kind);
  if (!expected) {
    return SystemCallError::kInvalid;
  }
  if (size != expected) {
    return SystemCallError::kBufferTooSmall;
  }
  if (!isWritable(caller.addressSpace(), buffer, size)) {
    return SystemCallError::kFault;
  }

  ThreadRights rights;
  auto thread = resolve(caller, value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, ThreadRights::kReadState)) {
    return SystemCallError::kAccessDenied;
  }

  // Copied under the thread's lock into the kernel's buffer, and out to the caller after, since
  // copying to user memory can fault.
  StateBuffer state;
  if (auto result = thread->readState(kind, &state); result != Thread::StateResult::kDone) {
    return stateError(result);
  }

  caller.addressSpace().copyIn(buffer, &state, size);
  return SystemCallError::kSuccess;
}

SystemCallError threadWriteState(ThreadHandle value, ThreadStateKind kind, const void *buffer,
                                 size_t size) {
  auto &caller = *currentProcess();

  auto expected = stateSize(kind);
  if (!expected) {
    return SystemCallError::kInvalid;
  }
  if (size != expected) {
    return SystemCallError::kBufferTooSmall;
  }

  StateBuffer state;
  if (!caller.addressSpace().copyOut(&state, buffer, size)) {
    return SystemCallError::kFault;
  }

  ThreadRights rights;
  auto thread = resolve(caller, value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, ThreadRights::kWriteState)) {
    return SystemCallError::kAccessDenied;
  }

  return stateError(thread->writeState(kind, &state));
}

SystemCallError threadContinue(const ThreadGeneralState *general, const ThreadVectorState *vector) {
  auto &space = currentProcess()->addressSpace();

  ThreadGeneralState generalState;
  if (!space.copyOut(&generalState, general, sizeof(generalState))) {
    return SystemCallError::kFault;
  }

  ThreadVectorState vectorState;
  if (vector && !space.copyOut(&vectorState, vector, sizeof(vectorState))) {
    return SystemCallError::kFault;
  }

  // On success the result is not stored: the thread returns to the state it gave.
  return stateError(currentThread()->continueWith(generalState, vector ? &vectorState : nullptr));
}

SystemCallError processSuspend(ProcessHandle value, SuspendHandle *suspension) {
  auto &caller = *currentProcess();
  if (!isWritable(caller.addressSpace(), suspension)) {
    return SystemCallError::kFault;
  }

  ProcessRights rights;
  auto error = SystemCallError::kSuccess;
  auto process = resolveUserProcess(caller, value, rights, error);
  if (!process) {
    return error;
  }
  if (!hasRights(rights, ProcessRights::kInspect) && !hasRights(rights, ProcessRights::kSuspend)) {
    return SystemCallError::kAccessDenied;
  }

  SuspensionRef created(new Suspension(process));
  if (!chargeCreated(caller, *created, sizeof(Suspension))) {
    return SystemCallError::kNoMemory;
  }

  report(caller, suspension, created, SuspendRights::kAll);
  return SystemCallError::kSuccess;
}

SystemCallError processThread(ProcessHandle value, uint64_t threadId, ThreadRights rights,
                              ThreadHandle *thread) {
  auto &caller = *currentProcess();
  if (!isWritable(caller.addressSpace(), thread)) {
    return SystemCallError::kFault;
  }

  if (!hasRights(ThreadRights::kAll, rights)) {
    return SystemCallError::kInvalid;
  }

  ProcessRights held;
  auto error = SystemCallError::kSuccess;
  auto process = resolveUserProcess(caller, value, held, error);
  if (!process) {
    return error;
  }
  if (!hasRights(held, ProcessRights::kInspect)) {
    return SystemCallError::kAccessDenied;
  }
  if (!hasRights(kInspectThreadRights, rights) && !hasRights(held, ProcessRights::kControl)) {
    return SystemCallError::kAccessDenied;
  }

  auto found = process->findThread(threadId);
  if (!found) {
    return SystemCallError::kNotFound;
  }

  report(caller, thread, found, rights);
  return SystemCallError::kSuccess;
}

namespace {
// processReadMemory and processWriteMemory: moves `size` bytes between the caller's buffer and the
// target's memory a page at a time, through a kernel buffer, since one address space's memory
// cannot be copied to another's directly.
SystemCallError transferMemory(ProcessHandle value, uintptr_t address, void *buffer, size_t *size,
                               bool write) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  size_t wanted;
  if (!space.copyOut(&wanted, size, sizeof(wanted)) || !isWritable(space, size)) {
    return SystemCallError::kFault;
  }

  ProcessRights rights;
  auto error = SystemCallError::kSuccess;
  auto process = resolveUserProcess(caller, value, rights, error);
  if (!process) {
    return error;
  }
  if (!hasRights(rights, write ? ProcessRights::kControl : ProcessRights::kInspect)) {
    return SystemCallError::kAccessDenied;
  }

  // Held for the copy, so a process ending meanwhile cannot free the tables being read.
  auto target = process->addressSpaceRef();
  if (!target) {
    return SystemCallError::kNotFound;
  }

  // Code is written only by a caller that could have made it: see processSetAddressSpaceRights.
  auto executableAllowed = hasRights(caller.addressSpaceRights(), AddressSpaceRights::kExecute);
  auto refused = false;

  // A debugger, which controls the process, has a page its pager has not supplied brought in, as
  // the process's own access would: code the program has not run yet is where breakpoints go. A
  // crash reporter, which may only inspect, is not made to wait on a pager that may be stopped or
  // gone. A thread serving a pager never waits for one, since that may be itself.
  auto askPager = hasRights(rights, ProcessRights::kControl) && !currentThread()->servicingPager();

  std::unique_ptr<uint8_t[]> staging(new uint8_t[kPageSize]);
  size_t done = 0;
  while (done < wanted) {
    auto chunk = std::min(wanted - done, kPageSize);
    auto *mine = addPtr(buffer, done);

    size_t moved;
    if (write) {
      if (!space.copyOut(staging.get(), mine, chunk)) {
        return SystemCallError::kFault;
      }
      moved = target->writeMemory(address + done, staging.get(), chunk, executableAllowed, askPager,
                                  refused);
    } else {
      if (!isWritable(space, mine, chunk)) {
        return SystemCallError::kFault;
      }
      moved = target->readMemory(address + done, staging.get(), chunk, askPager);
      space.copyIn(mine, staging.get(), moved);
    }

    done += moved;
    if (moved < chunk) {
      break;
    }
  }

  space.copyIn(size, &done, sizeof(done));
  if (done || !wanted) {
    return SystemCallError::kSuccess;
  }
  return refused ? SystemCallError::kAccessDenied : SystemCallError::kFault;
}
} // namespace

SystemCallError processReadMemory(ProcessHandle process, uintptr_t address, void *buffer,
                                  size_t *size) {
  return transferMemory(process, address, buffer, size, false);
}

SystemCallError processWriteMemory(ProcessHandle process, uintptr_t address, const void *buffer,
                                   size_t *size) {
  return transferMemory(process, address, const_cast<void *>(buffer), size, true);
}

SystemCallError processRegions(ProcessHandle value, uintptr_t after, RegionEntry *entries,
                               size_t *count) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  size_t capacity;
  if (auto error = readCapacity(space, count, kMaxRegionBatch, capacity);
      error != SystemCallError::kSuccess) {
    return error;
  }
  if (!isWritable(space, entries, capacity * sizeof(RegionEntry))) {
    return SystemCallError::kFault;
  }

  ProcessRights rights;
  auto error = SystemCallError::kSuccess;
  auto process = resolveUserProcess(caller, value, rights, error);
  if (!process) {
    return error;
  }
  if (!hasRights(rights, ProcessRights::kInspect)) {
    return SystemCallError::kAccessDenied;
  }

  auto target = process->addressSpaceRef();
  if (!target) {
    return SystemCallError::kNotFound;
  }

  // Staged on the kernel stack, as processList does, since the walk holds a spinlock.
  RegionEntry staged[kMaxRegionBatch];
  auto found = target->regions(after, staged, capacity);
  space.copyIn(entries, staged, found * sizeof(RegionEntry));
  space.copyIn(count, &found, sizeof(found));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
