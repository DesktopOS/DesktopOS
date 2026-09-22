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
#include <deque>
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

// Single-threaded coroutine executor. Drains ready continuations before waiting on its port.
// The ready queue and Operation lifetimes are unsynchronized; use each executor only from
// its owning thread. Separate executors can run concurrently. See library/executor.md.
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

  // Resumes what is ready, and whatever that readies in turn, until nothing is. Never waits on the
  // port and ignores stop(). Called outside run(), after stopping a transport or window: those
  // queue their waiters rather than resume them, and this runs them while everything they reference
  // still exists. A continuation that readies itself forever keeps this from returning.
  void drain();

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

// A mutex a coroutine waits at rather than blocks at.
//
// The executor is single threaded, so this is not about two processors: it is about two coroutines
// interleaved across a suspension. A driver that owns one bounce buffer and one command register
// has a critical section that spans an await, and nothing about a single thread keeps a second
// caller out of it -- the first one suspends, and the executor runs the second.
//
// Ownership is handed to the next waiter rather than released, for the reason the queue exists at
// all: a waiter resumed through the ready queue would otherwise find the lock taken by whoever
// arrived in between.
class Export AsyncMutex {
public:
  // Releases the lock when it goes out of scope. Move-only, and a moved-from guard releases
  // nothing.
  class Export Guard {
  public:
    Guard() = default;
    explicit Guard(AsyncMutex *mutex) : mutex_(mutex) {}
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;
    Guard(Guard &&other) noexcept : mutex_(other.mutex_) { other.mutex_ = nullptr; }
    ~Guard();

  private:
    AsyncMutex *mutex_ = nullptr;
  };

  class Export Awaiter {
  public:
    explicit Awaiter(AsyncMutex &mutex) : mutex_(mutex) {}

    // Named by the language rather than by choice, as in the promise types above.
    bool await_ready();
    void await_suspend(std::coroutine_handle<> waiter);
    Guard await_resume() { return Guard(&mutex_); }

  private:
    AsyncMutex &mutex_;
  };

  explicit AsyncMutex(Executor &executor) : executor_(executor) {}

  // `auto held = co_await mutex.lock();` -- the guard has to be kept, or the section ends at the
  // semicolon.
  Awaiter lock() { return Awaiter(*this); }

private:
  void unlock();

  Executor &executor_;
  bool locked_ = false;
  std::deque<std::coroutine_handle<>> waiters_;

  friend class Guard;
  friend class Awaiter;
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
