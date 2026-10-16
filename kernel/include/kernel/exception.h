/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exception and suspension objects
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <atomic>
#include <base/system/exception.h>
#include <base/system/thread.h>
#include <kernel/object.h>
#include <kernel/process.h>

// The kernel side of common-include/base/system/exception.h. See kernel/exceptions.md.
namespace desktop::kernel {
class Exception;
class Suspension;
typedef boost::intrusive_ptr<Exception> ExceptionRef;
typedef boost::intrusive_ptr<Suspension> SuspensionRef;

// One exception offered to one stage, held through the handle its channel message carried. The
// faulting thread waits on it until it is decided: by exceptionResolve, or by its last handle
// closing, which passes it on.
class Exception : public Object {
public:
  using Rights = ExceptionRights;

  ObjectType type() const override { return ObjectType::kException; }

  explicit Exception(ThreadRef thread);

  Thread &thread() { return *thread_; }

  // Decides the exception, once. False if it was already decided, or abandoned because its thread
  // stopped waiting (it is being terminated).
  bool resolve(ExceptionResolution resolution);

  // What it was decided as. Valid once the faulting thread's wait on it returns.
  ExceptionResolution resolution() const { return resolution_; }

  // The faulting thread gave up waiting; later decisions are refused.
  void abandon();

  // Counts handles, so the last to close passes the exception on: a handle can close from a table,
  // from an unread message, or with its channel.
  void handleOpened(HandleRights rights) override;
  void handleClosed(HandleRights rights) override;

private:
  ThreadRef thread_;
  std::atomic<int> handles_ = 0;

  // Under lock_.
  bool decided_ = false;
  ExceptionResolution resolution_ = ExceptionResolution::kPass;
};

// A suspension of a thread or a process, ended when its last handle closes.
class Suspension : public Object {
public:
  using Rights = SuspendRights;

  ObjectType type() const override { return ObjectType::kSuspend; }

  explicit Suspension(ThreadRef thread);
  explicit Suspension(ProcessRef process);
  ~Suspension();

private:
  ThreadRef thread_;
  ProcessRef process_;
};

// The architecture's half of the thread state calls, in arch/<arch>/context.cpp. Each converts
// between a trap frame and the structure common-include/base/system/thread.h describes. The write
// functions refuse (returning false, changing nothing) state the thread could not resume with.
void readGeneralState(const TrapFrame &frame, uintptr_t threadPointer, ThreadGeneralState &state);
bool writeGeneralState(TrapFrame &frame, const ThreadGeneralState &state);
void readVectorState(const TrapFrame &frame, ThreadVectorState &state);
bool writeVectorState(TrapFrame &frame, const ThreadVectorState &state);

// The thread pointer a general state would set, which the caller applies to the thread.
uintptr_t threadPointerOf(const ThreadGeneralState &state);

// Whether a thread stopped with this frame single-steps: on x86_64 its trap flag, on aarch64
// Thread::singleStep. setSingleStep changes it, for the thread the frame belongs to.
bool readSingleStep(const TrapFrame &frame, const Thread &thread);
void writeSingleStep(TrapFrame &frame, Thread &thread, bool step);
} // namespace desktop::kernel
