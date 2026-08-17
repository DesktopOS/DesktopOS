/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Coroutine executor
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/port.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/systemcall.h>
#include <coroutine>
#include <desktop/export.h>
#include <exception>
#include <stdint.h>

namespace desktop::base {

// One suspended await, living in the frame of the coroutine that is waiting.
//
// This is what a binding's key points at, rather than the coroutine handle itself, because the
// packet carries a status and the coroutine has to be able to read it: the key is the only thing
// that comes back, so it has to name something with room for the answer.
struct Operation {
  std::coroutine_handle<> handle;
  SystemCallError status = SystemCallError::kSuccess;

  // Set when the coroutine that was waiting has gone and a packet naming this is still on its way.
  // The executor throws it away rather than following the handle, which is why this outlives the
  // frame it was awaited in: a level source can report once more between the packet that woke the
  // coroutine and the coroutine finishing, and that report names this.
  bool abandoned = false;
};

// A coroutine that runs to completion on an executor and is not waited for.
//
// The frame destroys itself when it finishes, which is what makes it detached: nothing holds a
// handle to it afterwards, so there is nothing to close and nothing to leak.
struct Task {
  // The names below are the language's rather than a style choice: the compiler looks each of them
  // up by spelling when it rewrites a coroutine, so they stay snake_case.
  struct promise_type {
    Task get_return_object() {
      return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
    }

    // Suspended before its first line, so that spawning is queueing rather than running: a task
    // that ran to its first await inside spawn would be one whose caller it stole.
    std::suspend_always initial_suspend() const noexcept { return {}; }

    std::suspend_never final_suspend() const noexcept { return {}; }
    void return_void() const noexcept {}

    // A task is detached: final_suspend is suspend_never, so the frame destroys itself and nothing
    // holds a handle to it afterwards. There is therefore nobody to deliver an exception to, and
    // nowhere to store one that would ever be read.
    //
    // std::terminate rather than a trap, so that it goes the way an exception escaping any other
    // detached context goes -- through the terminate handler, which reports before it aborts.
    void unhandled_exception() const noexcept { std::terminate(); }
  };

  std::coroutine_handle<promise_type> handle;
};

// Runs coroutines, and is where they wait.
//
// One port, and a queue of its own for continuations that are ready now. The port is entered only
// when that queue is empty, so the kernel is on the path when something has to be waited for and
// not when one coroutine simply follows another.
//
// One thread runs one executor. Several of these, a thread each, is how a program does more at
// once; several threads in the same one is not.
//
// The port would allow it and is why a port is what this is built on: it hands each waiter a
// distinct packet, so threads blocked in the same wait come back with different work rather than
// with the same work twice. What was never finished is everything after a packet is taken. Two
// things would have to change for the promise the port makes to reach the caller:
//
//   the ready queue      run() drains it and ready() fills it, both with plain reads and writes of
//                        the members below. Two threads can take the same continuation before
//                        either moves head_, which resumes one coroutine twice, and count_ is
//                        unsigned, so racing decrements walk it off the bottom into the whole ring.
//
//   an operation's life  run() deletes an abandoned one while Awaitable's destructor may be
//                        deciding whether to delete it or mark it, with nothing between them.
//
// Until then a completion goes through the one queue below whoever it arrives on, which is the
// queue the port was supposed to make unnecessary. The RPC client and server in <base/rpc/> record
// the same rule for the same reason.
//
// Marked on the class rather than on each member, so that whatever the class comes to have -- a
// vtable, a typeinfo -- is exported with it rather than being remembered separately.
class Export Executor {
public:
  Executor();

  // No destructor: the port closes itself, which is the whole of what there was to do.

  // Whether the port was created. There is nothing to run on if it was not.
  //
  // Asked rather than raised, because an executor is a member of things that are built before
  // anything is in a position to answer a failure -- and because a program with nowhere to wait has
  // nothing to do but say so and exit.
  bool valid() const { return port_.valid(); }

  PortHandle port() const { return port_.handle(); }

  // Queues a continuation to be resumed by the thread running this. Full means resuming it here
  // instead, which is deeper on the stack but never drops work.
  void ready(std::coroutine_handle<> handle);

  // Queues a task's first step.
  void spawn(Task task) { ready(task.handle); }

  // Resumes what is ready, then waits for something to become ready, until stopped. Packets that
  // are not a binding's are handed to `stray`, which may be null.
  void run(void (*stray)(const PortPacket &) = nullptr);

  // Ends the loop. It is read between packets, so a run that is inside a wait ends when that wait
  // does.
  void stop() { running_ = false; }

private:
  // Bounded because user space has no growable container to spare and a queue that could fail to
  // grow would be one that dropped a continuation. Overflow resumes inline instead.
  static constexpr size_t kQueued = 64;

  std::coroutine_handle<> queued_[kQueued];
  size_t head_ = 0;
  size_t count_ = 0;
  Port port_;
  bool running_ = false;
};

// Suspends until the object reports ready on the executor's port.
//
// What comes back is the packet's status: kSuccess for a source that became ready, and kCanceled
// for a handle that was closed while this was waiting -- which is why awaiting one is worth
// checking rather than assuming.
//
// A counting source may report when there is nothing left to read, since whether it is still ready
// is asked as the previous packet is delivered. Whoever awaits one reads until the source says it
// is empty rather than assuming a packet means an item.
class Export Awaitable {
public:
  Awaitable(Executor &executor, Handle object) : executor_(executor), object_(object) {}
  ~Awaitable();

  // Named by the language, like the promise above.
  bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> handle) noexcept;

  SystemCallError await_resume() const noexcept {
    return operation_ ? operation_->status : status_;
  }

private:
  Executor &executor_;
  Handle object_;

  // Not in this object, and therefore not in the coroutine frame, because a packet naming it can
  // still be on its way when the frame goes.
  Operation *operation_ = nullptr;

  // Why there is no operation, for a binding that could not be made.
  SystemCallError status_ = SystemCallError::kSuccess;
};
} // namespace desktop::base
