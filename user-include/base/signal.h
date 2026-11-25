/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Signal dispositions
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/port.h>
#include <desktop/export.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>

// Signal-handler registrations and where the C library runs them. Nothing is delivered
// asynchronously: a handler runs on a thread of the program's at a point the library defines.
//
// - SIGINT, SIGTERM, SIGHUP, SIGWINCH, SIGALRM and SIGCHLD are events on the process's attention
//   object (see common-include/base/system/attention.h and kernel/attention.md). sigaction tells
//   the kernel which to catch and ignore; one with neither takes the kernel's default, which ends
//   the program with 128 plus the signal, or drops SIGWINCH and SIGCHLD. A caught one waits on the
//   object until a blocking call of a thread not holding it (sigprocmask), or the attention thread,
//   takes it and runs its handler. The interrupted call then fails with EINTR, or carries on for a
//   handler with SA_RESTART, as POSIX has it; see kernel/attention.md#the-c-library for which calls
//   block. SIGALRM comes from setitimer(ITIMER_REAL) and alarm() (alarm.cpp), and SIGCHLD when a
//   child started with posix_spawn ends. Ignoring SIGCHLD, or SA_NOCLDWAIT, leaves children
//   uncollected (base/spawn.h's endedChildrenReleased).
// - SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGTRAP handlers run on the faulting thread for the
//   exceptions that stand for them; see library/base/faults.cpp and kernel/exceptions.md.
// - raise() and a kill() naming the calling process run the handler on the calling thread before
//   returning. A signal with no handler takes its default action, which for everything but
//   SIGCHLD, SIGCONT, SIGURG and SIGWINCH ends the program with status 128 plus the signal. For
//   the attention signals that is the kernel's default, as if another program had posted it; for
//   the rest it is raised first as a software exception so a crash handler sees it.
// - kill() naming a child started with posix_spawn posts an attention signal to its object, and
//   SIGKILL ends it. Any other signal is EINVAL, and any other process EPERM if it exists, since a
//   process ID is not a handle.
//
// No other signal reaches a program: a handler sigaction installs for one runs only when the
// program raises it, and sigwait on a set of only such signals is EINVAL. There is no queue: a
// signal posted again before it is taken runs its handler once.
namespace desktop::base {

// Records the action sigaction() set and returns the previous one. Either pointer may be null, as
// with sigaction. False for a signal number out of range (sigaction's EINVAL).
Export bool setSignalAction(int signal, const struct sigaction *action, struct sigaction *previous);

// Runs the program's handler for `signal`, with its sa_mask and the signal held as a kernel holds
// them and the caller's mask restored afterward. False if there is none, it is the default, or it
// is ignored, in which case the caller continues.
Export bool deliverSignal(int signal);

// Whether `signal` is one an exception stands for: SIGSEGV, SIGBUS, SIGILL, SIGFPE or SIGTRAP.
bool synchronousSignal(int signal);

// Whether the calling thread is running a handler for a fault, and if so the fault's program
// counter and the address it touched (zero where there is none) in `fault`. A handler that ends
// the program by a signal, as Chromium's raises the fault's signal again once it has printed a
// stack trace, ends it with these as its software exception's data.
bool faultBeingHandled(uint64_t fault[2]);

// Starts the thread that turns exceptions into calls to those signals' handlers, once. Called
// when one of them is first given a handler.
void startSignalDispatcher();

// sigaltstack: the calling thread's alternate stack for handlers that ask for it. Returns zero or
// an errno value.
int setAlternateStack(const stack_t *stack, stack_t *previous);

// The attention event `signal` stands for (kSignalInterrupt and the rest in object.h), or zero for
// a signal that is not one.
Export uint32_t attentionEventOf(int signal);

// Tells the kernel what sigaction() now asks of an attention signal. Called by setSignalAction.
void noteAttentionAction(int signal, const struct sigaction &action);

// Watches, on a port of the caller's, for what the calling thread should stop waiting for: the
// caught attention events it does not hold. Watches nothing while the thread runs a handler, or
// when nothing is caught. The binding is cancelled when this goes, so the port can then be drained
// and closed. Every interruptible wait here is a port wait with one of these beside its sources.
class Export AttentionWatch {
public:
  AttentionWatch() = default;
  explicit AttentionWatch(PortHandle port) { watch(port); }
  ~AttentionWatch() { cancel(); }

  AttentionWatch(const AttentionWatch &) = delete;
  AttentionWatch &operator=(const AttentionWatch &) = delete;

  // Binds on `port`, replacing any binding this made, as after one reported.
  void watch(PortHandle port);
  void cancel();

  // Whether `packet` came from a watch: its key is one no source uses. Any thread's, since threads
  // can share a port (an epoll set's), and a wait finding another's has been woken for it just the
  // same.
  static bool reports(const PortPacket &packet);

private:
  PortHandle port_;
  uintptr_t key_ = 0;
  bool bound_ = false;
};

// An AttentionWatch for a port that many waits share, as a wait set's: each thread's binding there
// outlives the wait that made it, and is made again only once it has reported or the events the
// thread should stop for have changed, rather than made and cancelled around every wait. A report
// any thread takes is passed to reported(), since it uses up the binding of the thread whose key it
// carries. release() cancels every thread's binding, before the port is drained and closed.
//
// A binding left between waits reports an event that arrives then to the next wait on the port,
// where interruptible() finds no handler ran during that wait, unless the event is still waiting,
// and waits again.
class Export SharedAttentionWatch {
public:
  SharedAttentionWatch() = default;
  ~SharedAttentionWatch() { release(); }

  SharedAttentionWatch(const SharedAttentionWatch &) = delete;
  SharedAttentionWatch &operator=(const SharedAttentionWatch &) = delete;

  // Makes sure the calling thread's binding on `port`, always the same port, is in place for what
  // it should stop for now.
  void watch(PortHandle port);

  // A packet a wait took for which AttentionWatch::reports is true.
  void reported(const PortPacket &packet);

  void release();

private:
  struct Binding {
    uintptr_t key = 0;
    uint32_t events = 0;
  };

  // A thread that ended leaves its binding, which a later thread with the same key takes over, so
  // the list is cut back past this many by cancelling the others.
  static constexpr size_t kMostBindings = 32;

  PortHandle port_;
  pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
  Binding bindings_[kMostBindings];
  size_t count_ = 0;
};

// How many handlers have run, and how many of those had no SA_RESTART. A blocking call reads this
// as it starts, so it can tell whether a handler ran while it waited, on any thread.
struct AttentionMark {
  uint64_t handled = 0;
  uint64_t interrupting = 0;
};
Export AttentionMark attentionMark();

// Run by a blocking call whose AttentionWatch reported: runs, on the calling thread, the handlers
// for the caught events waiting that it does not hold. True if the call should fail with EINTR: a
// handler ran since `mark`, here or on another thread, and either `restartable` is false (poll,
// sleep and the waits POSIX never resumes) or the handler had no SA_RESTART. False otherwise, and
// the call waits again.
Export bool dispatchAttention(const AttentionMark &mark, bool restartable);

// Runs `call`, which returns an errno and EINTR when its AttentionWatch reported, until it returns
// anything else or a handler decides it fails with EINTR. Run outside every lock the call takes,
// since a handler may call back into the library.
template <typename Call> int interruptible(bool restartable, Call call) {
  auto mark = attentionMark();
  for (;;) {
    int error = call();
    if ((error != EINTR) || dispatchAttention(mark, restartable)) {
      return error;
    }
  }
}

// Waits on a port of its own for one of `signals` on `object`, until `deadline` (see
// base/system/time.h), beside an AttentionWatch. Zero once one is set, ETIMEDOUT once the deadline
// passes, EINTR when the watch reports first, ENOMEM if the wait could not be made.
Export int awaitSignals(Handle object, uint32_t signals, uint64_t deadline);

// sigprocmask and pthread_sigmask: the calling thread's held signals. Only the attention signals
// mean anything held: one stays waiting while every thread that could take it holds it. Releasing
// one that is waiting runs its handler before this returns. Zero or an errno.
Export int holdSignals(int how, const sigset_t *set, sigset_t *previous);

// sigpending: the attention signals waiting to be taken.
Export void pendingSignals(sigset_t *set);

// sigsuspend and pause: waits with `mask` held (the current mask if null) until a handler runs,
// and restores the mask. Always EINTR, or ENOMEM if the wait could not be made.
Export int suspendForSignal(const sigset_t *mask);

// sigtimedwait: takes one of the attention signals in `set` without running its handler, waiting
// until `deadline` for one. EAGAIN once it passes, EINTR if another signal's handler ran.
Export int awaitSignal(const sigset_t *set, uint64_t deadline, int *signal);

// setitimer(ITIMER_REAL): arms the timer to post SIGALRM `value` nanoseconds from now and every
// `interval` after that, or disarms it for a zero `value`, reporting what was left of the previous
// setting. Zero or EAGAIN if the thread that posts could not be started.
Export int setRealTimer(uint64_t value, uint64_t interval, uint64_t *oldValue,
                        uint64_t *oldInterval);

// getitimer(ITIMER_REAL): what is left, zero when disarmed, and the period.
Export void realTimer(uint64_t *value, uint64_t *interval);

// Starts a thread that takes caught attention events as they arrive and runs their handlers, for a
// program whose threads may not reach a blocking call soon, such as an interpreter running a loop
// it checks a flag in. Its handlers then run beside the program's other threads, and every
// interruptible call blocked when one ran fails with EINTR unless it had SA_RESTART. Idempotent;
// false if the thread could not be started.
Export bool startAttentionThread();

// For a language runtime that takes attention events itself, as Go's does on a thread of its own
// waiting on the attention object: `events` (kSignalInterrupt and the rest) are caught while
// claimed, whatever sigaction records, and this library takes none of them, at a blocking call,
// at sigprocmask releasing one or on the attention thread, and holds none of them for a thread's
// mask. Releasing a claim gives each back the action sigaction records. Zero, or EINVAL for an
// event that is not an attention event. __desktop_claimAttention is the same for C linkage.
long claimAttention(uint32_t events, bool claimed);
} // namespace desktop::base

extern "C" Export long __desktop_claimAttention(uint32_t events, int claimed);
