/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Coroutine executor
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/port.h>
#include <base/readylink.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/systemcall.h>
#include <coroutine>
#include <deque>
#include <desktop/export.h>
#include <exception>
#include <functional>
#include <mutex>
#include <stdint.h>
#include <vector>

namespace desktop::base {

// One suspended await, stored in the waiting coroutine's frame.
//
// A binding's key points at this rather than at the coroutine handle because the packet carries a
// status the coroutine needs, and the key is all that comes back.
struct Operation {
  std::coroutine_handle<> handle;
  SystemCallError status = SystemCallError::kSuccess;

  // What the latest packet reported: the watched signals that fired it, all of the object's
  // signals, and its count, as hints (see PortPacket in <base/system/port.h>).
  uint32_t trigger = 0;
  uint32_t observed = 0;
  uint64_t count = 0;

  // Set when a packet arrived with no coroutine waiting, which only a Watch allows: its binding
  // outlives each await. The next await takes it rather than suspending.
  bool pending = false;

  // Set when the waiting coroutine is gone but a packet referring to this may still arrive. The
  // executor discards such packets instead of resuming the handle, which is why this outlives the
  // frame: a Watch's binding can report once more between the packet that woke the coroutine and
  // the Watch being destroyed.
  bool abandoned = false;
};

// A detached coroutine that runs to completion on an executor.
//
// The frame destroys itself when finished, so nothing holds a handle to it afterwards.
struct Task {
  // These names are required by the language (the compiler looks them up by spelling), so they stay
  // snake_case.
  struct promise_type : ReadyLink {
    Task get_return_object() {
      return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
    }

    // Suspended before its first line, so spawning only queues the task rather than running it
    // inside the caller.
    std::suspend_always initial_suspend() const noexcept { return {}; }

    std::suspend_never final_suspend() const noexcept { return {}; }
    void return_void() const noexcept {}

    // A task is detached (final_suspend is suspend_never), so there is nobody to deliver an
    // exception to.
    //
    // std::terminate rather than a trap, so it goes through the terminate handler like any other
    // escaped exception, which reports before aborting.
    void unhandled_exception() const noexcept { std::terminate(); }
  };

  std::coroutine_handle<promise_type> handle;
};

// Single-threaded coroutine executor. Drains ready continuations before waiting on its port.
// The ready queue and Operation lifetimes are unsynchronized; use each executor only from
// its owning thread, except post and stop, which any thread may call. Separate executors can run
// concurrently. See library/executor.md.
class Export Executor {
public:
  Executor();

  // Takes any coroutines still queued off the queue without resuming them, so a frame that outlives
  // this does not touch it when destroyed.
  ~Executor();

  // Whether the port was created; without it there is nothing to run on.
  //
  // Reported rather than thrown, because executors are members of objects constructed before
  // anything can handle a failure, and a program with nothing to wait on can only report and exit.
  bool valid() const { return port_.valid(); }

  PortHandle port() const { return port_.handle(); }

  // Queues a continuation to be resumed by this executor's thread, never inside this call. The
  // queue runs through the coroutines' frames (see ReadyLink), so it has no bound and allocates
  // nothing. Readying a coroutine that is already queued, has finished, or whose promise is not a
  // ReadyLink ends the program here, as does readying one whose frame is gone until its memory is
  // reused.
  void ready(std::coroutine_handle<> handle);

  // Queues a task's first step.
  void spawn(Task task) { ready(task.handle); }

  // Awaited by background work, to go on only with time the executor would otherwise spend waiting:
  // the caller resumes once nothing else is ready and the port holds nothing that would make
  // anything ready. One such coroutine resumes at a time, and the port is looked at again before
  // the next, so work that arrives meanwhile goes first. drain leaves them waiting. See
  // library/executor.md#background-work.
  class IdleAwaiter {
  public:
    explicit IdleAwaiter(Executor &executor) : executor_(executor) {}
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> handle) { executor_.queue(executor_.idle_, handle); }
    void await_resume() const noexcept {}

  private:
    Executor &executor_;
  };

  IdleAwaiter idle() { return IdleAwaiter(*this); }

  // Resumes ready continuations, then waits for more, until stopped. Packets not belonging to a
  // binding go to `stray`, which may be null.
  void run(void (*stray)(const PortPacket &) = nullptr);

  // Ends the loop, from any thread: a run waiting on its port wakes and returns. One made before
  // run starts is forgotten, since run starts the loop afresh.
  void stop();

  // Runs `work` on this executor's thread, from any thread: it is queued, and the executor's wait
  // wakes to run it with its other work, in the order posted. This is how another thread hands a
  // result to coroutines here; see Delivery in <base/delivery.h>. Work runs only inside run(), so
  // what is posted after the last run ends is destroyed with the executor without running.
  void post(std::function<void()> work);

  // Resumes ready continuations, and whatever they make ready, until none remain. Never waits on
  // the port and ignores stop(). Called outside run() after stopping a transport or window, which
  // queue their waiters rather than resuming them, so they run while everything they reference
  // still exists. A continuation that keeps readying itself prevents this from returning.
  void drain();

  // A message to be written by this thread's next wait; see writeAtWait. `finished` is told how the
  // write went, on this thread, and `bytes` and `handles` stay valid until then.
  struct WriteAtWait {
    ChannelHandle channel;
    const void *bytes = nullptr;
    size_t size = 0;
    const Handle *handles = nullptr;
    size_t handleCount = 0;
    void (*finished)(void *context, SystemCallError status) = nullptr;
    void *context = nullptr;
  };

  // Leaves one message for the calling thread's executor to write as it next waits, in the one
  // system call that does both. It is written sooner if a coroutine is resumed first or
  // flushWrites is called, so nothing else this thread does through an executor runs ahead of it.
  // A thread holds at most one; the caller flushes first.
  //
  // For a reply, or a call its sender will await, and nothing else, since it waits until the code
  // that sends it goes back to its executor, and a thread that blocks somewhere other than in an
  // executor's wait or an RPC call first needs to call flushWrites. See
  // library/executor.md#replying-and-waiting.
  static void writeAtWait(const WriteAtWait &write);

  // Writes the message writeAtWait left, if any.
  static void flushWrites();

private:
  // Wakes the port's wait with a user packet naming this, unless one is already on its way, which
  // keeps posting from filling the port. The caller holds postLock_.
  void wakeLocked();
  void runPosted();

  // Takes the coroutine at the front of the ready queue, or returns null if it is empty, and makes
  // its flow the thread's (see <base/readylink.h>).
  std::coroutine_handle<> next();

  // Puts a coroutine at the back of the list `head` heads, after the checks ready describes.
  void queue(ReadyLink &head, std::coroutine_handle<> handle);

  // Hands each packet a wait collected to the binding it names, or to `stray`.
  void dispatch(const PortPacket *packets, size_t count, void (*stray)(const PortPacket &));

  // The ready queue's head: its next is the front and its previous the back.
  ReadyLink queue_;

  // The head of the coroutines awaiting idle(), in the order they did.
  ReadyLink idle_;
  Port port_;
  std::atomic<bool> running_ = false;

  // Work posted from any thread, whether there is any, and whether a wake is on its way.
  std::mutex postLock_;
  std::vector<std::function<void()>> posted_;
  std::atomic<bool> hasPosted_ = false;
  bool woken_ = false;
};

// A mutex coroutines wait on without blocking the thread.
//
// The executor is single-threaded, so this protects against coroutines interleaving across a
// suspension, not other processors: a driver with one bounce buffer and one command register has a
// critical section spanning an await, and while the first caller is suspended the executor may run
// a second.
//
// Ownership is handed directly to the next waiter rather than released, since a waiter resumed
// through the ready queue would otherwise find the lock taken by someone who arrived in between.
class Export AsyncMutex {
public:
  // Releases the lock when destroyed. Move-only; a moved-from guard releases nothing.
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

    // Name required by the language, as in the promise types above.
    bool await_ready();
    void await_suspend(std::coroutine_handle<> waiter);
    Guard await_resume() { return Guard(&mutex_); }

  private:
    AsyncMutex &mutex_;
  };

  explicit AsyncMutex(Executor &executor) : executor_(executor) {}

  // `auto held = co_await mutex.lock();` The guard must be kept, or the critical section ends at
  // the semicolon.
  Awaiter lock() { return Awaiter(*this); }

private:
  void unlock();

  Executor &executor_;
  bool locked_ = false;
  std::deque<std::coroutine_handle<>> waiters_;

  friend class Guard;
  friend class Awaiter;
};

// The signals an await watches unless told otherwise: whatever the object reports for its primary
// condition, and its peer going away, for objects that have one. Every watchable object raises at
// least one of them except the pressure object and an event's user bits, which are named
// explicitly.
inline constexpr uint32_t kAwaitSignals = kSignalReady | kSignalPeerClosed;

// Suspends until one of `signals` is set on the object, with a one-shot binding on the executor's
// port (kWaitOnce in <base/system/object.h>).
//
// Returns the packet's status: kSuccess when a signal was set, or kCanceled if the handle was
// closed while waiting, so the result should be checked.
//
// A source can be found empty after resuming, since what woke it may have been taken already.
// Awaiters should read until the source reports empty rather than assuming one packet means one
// item.
class Export Awaitable {
public:
  Awaitable(Executor &executor, Handle object, uint32_t signals = kAwaitSignals)
      : executor_(executor), object_(object), signals_(signals) {}
  ~Awaitable();

  // What the packet reported, after resuming, or zero if nothing did: the watched signals that were
  // set, all of the object's signals, and its count.
  uint32_t trigger() const noexcept { return operation_ ? operation_->trigger : 0; }
  uint32_t observed() const noexcept { return operation_ ? operation_->observed : 0; }
  uint64_t count() const noexcept { return operation_ ? operation_->count : 0; }

  // Name required by the language, as above.
  bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> handle) noexcept;

  SystemCallError await_resume() const noexcept {
    return operation_ ? operation_->status : status_;
  }

private:
  Executor &executor_;
  Handle object_;
  uint32_t signals_;

  // Allocated separately from this object, and so from the coroutine frame, because a packet
  // referring to it can still arrive after the frame is gone.
  Operation *operation_ = nullptr;

  // Why there is no operation, when the binding could not be made.
  SystemCallError status_ = SystemCallError::kSuccess;
};

// Watches an object for as long as this exists, resuming whoever awaits it each time the object
// reports. One binding serves every wait, where an Awaitable makes and cancels one per wait; for a
// source read in a loop, such as a channel, that is two system calls saved on every wake.
//
// Awaiting returns at once if the object reported since the last await, and otherwise suspends
// until it does. Each await consumes every report made since the last, so a source must be drained
// before awaiting again, as with an Awaitable; a report can also be stale by the time it is taken.
//
// kCanceled is final: once the watched handle is closed, every await returns it without suspending.
// Any other failure to bind is returned the same way. Only one coroutine may await at a time.
//
// `signals` and `options` are objectWaitAsync's. A level binding (no options) on a signal nothing
// clears reports after every await until the Watch is destroyed, so watch such signals with
// kWaitEdge, or stop awaiting once they are seen.
class Export Watch {
public:
  Watch(Executor &executor, Handle object, uint32_t signals = kAwaitSignals, uint32_t options = 0);
  ~Watch();

  Watch(const Watch &) = delete;
  Watch &operator=(const Watch &) = delete;

  class Export Awaiter {
  public:
    explicit Awaiter(Watch &watch) : watch_(watch) {}

    // Names required by the language, as above.
    bool await_ready() const noexcept;
    void await_suspend(std::coroutine_handle<> handle) const noexcept;
    SystemCallError await_resume() const noexcept;

  private:
    Watch &watch_;
  };

  Awaiter operator co_await() noexcept { return Awaiter(*this); }

  // What the latest packet reported, or zero if nothing has, as for Awaitable.
  uint32_t trigger() const noexcept { return operation_ ? operation_->trigger : 0; }
  uint32_t observed() const noexcept { return operation_ ? operation_->observed : 0; }
  uint64_t count() const noexcept { return operation_ ? operation_->count : 0; }

private:
  Executor &executor_;
  Handle object_;

  // Allocated separately for the reason an Awaitable's is: a packet referring to it can still
  // arrive after this is gone.
  Operation *operation_ = nullptr;

  // Why there is no operation, when the binding could not be made.
  SystemCallError status_ = SystemCallError::kSuccess;
};
} // namespace desktop::base
