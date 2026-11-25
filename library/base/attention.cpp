/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Signals from the attention object
 *   Desktop Base Library
 **********************************************************/
#include <atomic>
#include <base/log.h>
#include <base/signal.h>
#include <base/system/attention.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/process.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>

// SIGINT, SIGTERM, SIGHUP, SIGWINCH, SIGALRM and SIGCHLD, built on the process's attention object
// (see kernel/attention.md). The kernel holds what each event does; this keeps it in step with
// sigaction and sigprocmask, and runs handlers where <base/signal.h> says.
namespace desktop::base {
namespace {

struct Mapping {
  int signal;
  uint32_t event;
};

// In the order handlers run when several are waiting at once.
constexpr Mapping kMappings[] = {
    {SIGHUP, kSignalHangUp},         {SIGINT, kSignalInterrupt}, {SIGTERM, kSignalTerminate},
    {SIGWINCH, kSignalWindowChange}, {SIGALRM, kSignalAlarm},    {SIGCHLD, kSignalChild},
    {SIGTSTP, kSignalStop},
};

// The exit code the kernel's default gives, for when this library takes the default itself.
long exitCodeOf(uint32_t event) {
  switch (event) {
  case kSignalInterrupt:
    return kInterruptExitCode;
  case kSignalTerminate:
    return kTerminateExitCode;
  case kSignalHangUp:
    return kHangUpExitCode;
  case kSignalAlarm:
    return kAlarmExitCode;
  default:
    return 0;
  }
}

// A key no port's own sources use: they are indices, IDs and counters. The low bits come from a
// thread-local address, so each thread's binding on a shared port is its own to cancel.
constexpr uintptr_t kWatchKey = uintptr_t{1} << 63;
thread_local char KeyTag;

uintptr_t watchKey() { return kWatchKey | (reinterpret_cast<uintptr_t>(&KeyTag) >> 1); }

// The handle every watch binds through, opened when something is first caught and kept.
pthread_once_t OpenOnce = PTHREAD_ONCE_INIT;
AttentionHandle Attention;

void openAttention() {
  if (attentionOpen(&Attention) != SystemCallError::kSuccess) {
    static constexpr char kNotOpened[] = "The attention object could not be opened.";
    logToPort(LogLevel::kError, logTag(), kNotOpened, sizeof(kNotOpened) - 1);
  }
}

AttentionHandle attention() {
  pthread_once(&OpenOnce, openAttention);
  return Attention;
}

// What the kernel is told, under ActionLock: an event is ignored if its signal is, caught if it has
// a handler or some thread holds it, so that it waits rather than ending the process, and takes the
// default otherwise. Caught is read without the lock by watches.
pthread_mutex_t ActionLock = PTHREAD_MUTEX_INITIALIZER;
uint32_t Handled = 0;
uint32_t Ignored = 0;
unsigned HeldBy[sizeof(kMappings) / sizeof(kMappings[0])] = {};
std::atomic<uint32_t> Caught = 0;
// The events a language runtime takes itself (__desktop_claimAttention): caught whatever sigaction
// records, never in Caught, and never held. Changed under ActionLock.
std::atomic<uint32_t> Claimed = 0;
AttentionAction Told[sizeof(kMappings) / sizeof(kMappings[0])] = {};

// The calling thread's sigprocmask, and the attention events in it.
thread_local sigset_t HeldSet = {};
thread_local uint32_t Held = 0;

// While the calling thread runs a handler, nothing more is dispatched on it: its blocking calls
// neither watch nor run handlers, as a signal is blocked during its own handler.
thread_local bool Handling = false;

// Taken to take events and run their handlers, so a call woken for an event another thread took
// learns whether that thread's handler ran only once it has.
pthread_mutex_t DispatchLock = PTHREAD_MUTEX_INITIALIZER;
std::atomic<uint64_t> HandlersRun = 0;
std::atomic<uint64_t> HandlersInterrupting = 0;

// Brings the kernel's action for mappings[index] in line with what is recorded. ActionLock is held.
void tellLocked(size_t index) {
  auto event = kMappings[index].event;
  auto claimed = (Claimed.load() & event) != 0;
  auto action = AttentionAction::kDefault;
  if (claimed) {
    action = AttentionAction::kCatch;
  } else if (Ignored & event) {
    action = AttentionAction::kIgnore;
  } else if ((Handled & event) || HeldBy[index]) {
    action = AttentionAction::kCatch;
  }

  // Caught is set before the kernel catches, so a watch made after the kernel holds an event binds
  // for it, and cleared after, for the same reason in reverse. Setting the default may end the
  // process here, if the event was waiting. A claimed event is caught but not this library's.
  auto caught = (action == AttentionAction::kCatch) && !claimed;
  if (caught) {
    (void)attention();
    Caught.fetch_or(event);
  }
  if (Told[index] != action) {
    Told[index] = action;
    (void)attentionSetAction(event, action);
  }
  if (!caught) {
    Caught.fetch_and(~event);
  }
}

size_t indexOf(uint32_t event) {
  for (size_t index = 0; index < sizeof(kMappings) / sizeof(kMappings[0]); ++index) {
    if (kMappings[index].event == event) {
      return index;
    }
  }
  return 0;
}

uint32_t eventsIn(const sigset_t &set) {
  uint32_t events = 0;
  for (const auto &mapping : kMappings) {
    if (sigismember(&set, mapping.signal) == 1) {
      events |= mapping.event;
    }
  }
  return events;
}

// Calls the handler sigaction recorded for `signal`, taking its default or ignoring it if that is
// what is recorded now.
void run(int signal, uint32_t event) {
  struct sigaction action{};
  (void)setSignalAction(signal, nullptr, &action);

  auto *handler = (action.sa_flags & SA_SIGINFO) ? reinterpret_cast<void *>(action.sa_sigaction)
                                                 : reinterpret_cast<void *>(action.sa_handler);
  if (handler == reinterpret_cast<void *>(SIG_IGN)) {
    return;
  }

  // Waiting because a thread held it, or reset meanwhile: the default ends the program as the
  // kernel's would, and drops a window change or a child that ended.
  if (!handler || (handler == reinterpret_cast<void *>(SIG_DFL))) {
    if (auto code = exitCodeOf(event)) {
      processExit(code);
    }
    return;
  }

  if (action.sa_flags & SA_RESETHAND) {
    struct sigaction reset{};
    reset.sa_handler = SIG_DFL;
    (void)setSignalAction(signal, &reset, nullptr);
  }

  // The handler runs with sa_mask held, and the signal itself unless SA_NODEFER, and the thread's
  // mask is put back afterward, as a kernel restores it when a handler returns. zsh's handler
  // relies on that: it holds every signal and, when it only queues the one it was given, returns
  // without releasing them. Put back while Handling is still set, so what that releases is not run
  // here, under DispatchLock, but by takeAndRun once this returns.
  sigset_t during = action.sa_mask;
  if (!(action.sa_flags & SA_NODEFER)) {
    sigaddset(&during, signal);
  }
  sigset_t saved{};
  Handling = true;
  (void)holdSignals(SIG_BLOCK, &during, &saved);
  if (action.sa_flags & SA_SIGINFO) {
    // Only the number: an event carries no sender, address or status.
    siginfo_t information{};
    information.si_signo = signal;
    information.si_code = SI_USER;
    action.sa_sigaction(signal, &information, nullptr);
  } else {
    action.sa_handler(signal);
  }
  (void)holdSignals(SIG_SETMASK, &saved, nullptr);
  Handling = false;

  // Counted once the handler has returned, under DispatchLock, so a call waiting on that lock to
  // learn what happened finds it counted.
  HandlersRun.fetch_add(1);
  if (!(action.sa_flags & SA_RESTART)) {
    HandlersInterrupting.fetch_add(1);
  }
}

// Takes `events` and runs their handlers. Returns the events taken.
//
// A handler that ran may have left waiting events released, by changing the mask, or caught, by
// installing a handler, and its own mask is put back once it returns; whatever that leaves for this
// thread to take is taken too, as a kernel delivers what a handler's return unblocks.
uint32_t takeAndRun(uint32_t events) {
  uint32_t taken = 0;
  pthread_mutex_lock(&DispatchLock);
  for (auto wanted = events; wanted;) {
    uint32_t now = 0;
    (void)attentionTake(wanted, &now);
    if (!now) {
      break;
    }
    for (const auto &mapping : kMappings) {
      if (now & mapping.event) {
        run(mapping.signal, mapping.event);
      }
    }
    taken |= now;
    wanted = Caught.load() & ~Held;
  }
  pthread_mutex_unlock(&DispatchLock);
  return taken;
}

// What the calling thread waits for, beside what its call waits for.
uint32_t watchedEvents() { return Handling ? 0 : (Caught.load() & ~Held); }

// Waits on `port`, which has an AttentionWatch, until `deadline`. kSuccess with the packet, or the
// wait's error.
SystemCallError waitOn(PortHandle port, PortPacket &packet, uint64_t deadline) {
  size_t count = 1;
  return portWait(port, &packet, &count, deadline);
}

// Takes every packet left on a port, so closing it releases their bindings.
void drain(PortHandle port) {
  PortPacket packets[4];
  for (;;) {
    size_t taken = 4;
    if ((portWait(port, packets, &taken, 0) != SystemCallError::kSuccess) || !taken) {
      return;
    }
  }
}

void *serve(void *) {
  // Watches everything: only caught events are ever set, so a handler installed later is served
  // without binding again.
  PortHandle port;
  if (portCreate(&port) != SystemCallError::kSuccess) {
    return nullptr;
  }

  auto handle = attention();
  for (;;) {
    if (objectWaitAsync(handle, port, watchKey(), kSignalAttention, kWaitOnce) !=
        SystemCallError::kSuccess) {
      break;
    }
    PortPacket packet{};
    if (waitOn(port, packet, kDeadlineNever) != SystemCallError::kSuccess) {
      break;
    }
    (void)takeAndRun(Caught.load());
  }

  static constexpr char kStopped[] = "The attention thread stopped.";
  logToPort(LogLevel::kError, logTag(), kStopped, sizeof(kStopped) - 1);
  return nullptr;
}

std::atomic<bool> ThreadStarted = false;
} // namespace

uint32_t attentionEventOf(int signal) {
  for (const auto &mapping : kMappings) {
    if (mapping.signal == signal) {
      return mapping.event;
    }
  }
  return 0;
}

void noteAttentionAction(int signal, const struct sigaction &action) {
  auto event = attentionEventOf(signal);
  if (!event) {
    return;
  }

  auto *handler = (action.sa_flags & SA_SIGINFO) ? reinterpret_cast<void *>(action.sa_sigaction)
                                                 : reinterpret_cast<void *>(action.sa_handler);
  pthread_mutex_lock(&ActionLock);
  Handled &= ~event;
  Ignored &= ~event;
  if (handler == reinterpret_cast<void *>(SIG_IGN)) {
    Ignored |= event;
  } else if (handler && (handler != reinterpret_cast<void *>(SIG_DFL))) {
    Handled |= event;
  }
  tellLocked(indexOf(event));
  pthread_mutex_unlock(&ActionLock);
}

void AttentionWatch::watch(PortHandle port) {
  cancel();
  auto events = watchedEvents();
  if (!events) {
    return;
  }

  port_ = port;
  key_ = watchKey();
  bound_ = objectWaitAsync(attention(), port, key_, events, kWaitOnce) == SystemCallError::kSuccess;
}

void AttentionWatch::cancel() {
  if (bound_) {
    (void)objectWaitCancel(attention(), port_, key_);
    bound_ = false;
  }
}

bool AttentionWatch::reports(const PortPacket &packet) {
  return (packet.type == PortPacket::Type::kSignal) && (packet.key & kWatchKey);
}

void SharedAttentionWatch::watch(PortHandle port) {
  auto events = watchedEvents();
  auto key = watchKey();

  pthread_mutex_lock(&lock_);
  port_ = port;
  size_t index = 0;
  while ((index < count_) && (bindings_[index].key != key)) {
    ++index;
  }

  if ((index < count_) && (bindings_[index].events == events)) {
    pthread_mutex_unlock(&lock_);
    return;
  }

  // Watching something else now, or nothing. A binding that reported meanwhile has already queued
  // its packet, which the next wait takes and passes to reported(), finding nothing under its key.
  if (index < count_) {
    (void)objectWaitCancel(attention(), port_, key);
    bindings_[index] = bindings_[--count_];
  }

  if (events) {
    // Full of bindings left by threads that ended: those still running bind again at their next
    // wait.
    if (count_ == kMostBindings) {
      for (size_t at = 0; at < count_; ++at) {
        (void)objectWaitCancel(attention(), port_, bindings_[at].key);
      }
      count_ = 0;
    }

    if (objectWaitAsync(attention(), port_, key, events, kWaitOnce) == SystemCallError::kSuccess) {
      bindings_[count_++] = {key, events};
    }
  }
  pthread_mutex_unlock(&lock_);
}

void SharedAttentionWatch::reported(const PortPacket &packet) {
  pthread_mutex_lock(&lock_);
  for (size_t index = 0; index < count_; ++index) {
    if (bindings_[index].key == packet.key) {
      bindings_[index] = bindings_[--count_];
      break;
    }
  }
  pthread_mutex_unlock(&lock_);
}

void SharedAttentionWatch::release() {
  pthread_mutex_lock(&lock_);
  for (size_t index = 0; index < count_; ++index) {
    (void)objectWaitCancel(attention(), port_, bindings_[index].key);
  }
  count_ = 0;
  pthread_mutex_unlock(&lock_);
}

AttentionMark attentionMark() { return {HandlersRun.load(), HandlersInterrupting.load()}; }

bool dispatchAttention(const AttentionMark &mark, bool restartable) {
  if (Handling) {
    return false;
  }

  // Locked even when nothing is caught here, so a call woken for an event another thread is still
  // handling waits for its handler before looking at the counts.
  (void)takeAndRun(Caught.load() & ~Held);

  auto now = attentionMark();
  return restartable ? (now.interrupting != mark.interrupting) : (now.handled != mark.handled);
}

int awaitSignals(Handle object, uint32_t signals, uint64_t deadline) {
  PortHandle port;
  if (portCreate(&port) != SystemCallError::kSuccess) {
    return ENOMEM;
  }
  if (objectWaitAsync(object, port, 0, signals, kWaitOnce) != SystemCallError::kSuccess) {
    (void)handleClose(port);
    return ENOMEM;
  }

  auto waited = SystemCallError::kSuccess;
  PortPacket packet{};
  {
    AttentionWatch watch(port);
    waited = waitOn(port, packet, deadline);
  }
  (void)objectWaitCancel(object, port, 0);
  drain(port);
  (void)handleClose(port);

  if (waited == SystemCallError::kTimedOut) {
    return ETIMEDOUT;
  }
  if (waited != SystemCallError::kSuccess) {
    return EIO;
  }
  return AttentionWatch::reports(packet) ? EINTR : 0;
}

int holdSignals(int how, const sigset_t *set, sigset_t *previous) {
  if (previous) {
    *previous = HeldSet;
  }
  if (!set) {
    return 0;
  }

  auto next = HeldSet;
  switch (how) {
  case SIG_BLOCK:
    for (int signal = 1; signal < NSIG; ++signal) {
      if (sigismember(set, signal) == 1) {
        sigaddset(&next, signal);
      }
    }
    break;
  case SIG_UNBLOCK:
    for (int signal = 1; signal < NSIG; ++signal) {
      if (sigismember(set, signal) == 1) {
        sigdelset(&next, signal);
      }
    }
    break;
  case SIG_SETMASK:
    next = *set;
    break;
  default:
    return EINVAL;
  }

  // SIGKILL and SIGSTOP cannot be held, as POSIX has it.
  sigdelset(&next, SIGKILL);
  sigdelset(&next, SIGSTOP);

  // A claimed event is not this library's to hold: its runtime takes it whatever masks say.
  auto before = Held;
  auto after = eventsIn(next) & ~Claimed.load();
  HeldSet = next;

  if (before != after) {
    pthread_mutex_lock(&ActionLock);
    for (size_t index = 0; index < sizeof(kMappings) / sizeof(kMappings[0]); ++index) {
      auto event = kMappings[index].event;
      if ((after & event) && !(before & event)) {
        ++HeldBy[index];
      } else if ((before & event) && !(after & event)) {
        --HeldBy[index];
      }
    }

    // The thread is changed before the kernel is told, so an event released and waiting is this
    // thread's to take below rather than a default the kernel takes for it.
    Held = after;
    for (size_t index = 0; index < sizeof(kMappings) / sizeof(kMappings[0]); ++index) {
      if ((before ^ after) & kMappings[index].event) {
        tellLocked(index);
      }
    }
    pthread_mutex_unlock(&ActionLock);
  }

  // What was released and is waiting is delivered now.
  if (auto released = before & ~after; released && !Handling) {
    (void)takeAndRun(released & Caught.load());
  }
  return 0;
}

void pendingSignals(sigset_t *set) {
  sigemptyset(set);
  uint32_t waiting = 0;
  if (Caught.load()) {
    (void)objectSignals(attention(), &waiting);
  }
  for (const auto &mapping : kMappings) {
    if (waiting & mapping.event) {
      sigaddset(set, mapping.signal);
    }
  }
}

int suspendForSignal(const sigset_t *mask) {
  // Marked before the mask is set, since setting it runs the handler of anything it releases that
  // was already waiting, and that handler is the one this returns for: a SIGCHLD that arrived
  // while it was held, between one sigsuspend and the next, would otherwise be handled here and
  // then waited for again.
  int result = EINTR;
  auto mark = attentionMark();
  sigset_t saved{};
  if (mask) {
    (void)holdSignals(SIG_SETMASK, mask, &saved);
  }

  for (;;) {
    if (attentionMark().handled != mark.handled) {
      break;
    }

    PortHandle port;
    if (portCreate(&port) != SystemCallError::kSuccess) {
      result = ENOMEM;
      break;
    }

    // With nothing it can take, this waits for good, as pause() does with every signal held or
    // none caught; the port then only waits.
    {
      AttentionWatch watch(port);
      PortPacket packet{};
      (void)waitOn(port, packet, kDeadlineNever);
    }
    drain(port);
    (void)handleClose(port);

    if (dispatchAttention(mark, false)) {
      break;
    }
  }

  if (mask) {
    (void)holdSignals(SIG_SETMASK, &saved, nullptr);
  }
  return result;
}

int awaitSignal(const sigset_t *set, uint64_t deadline, int *signal) {
  auto wanted = eventsIn(*set);
  auto mark = attentionMark();
  for (bool waited = false;; waited = true) {
    uint32_t taken = 0;
    if (wanted & Caught.load()) {
      (void)attentionTake(wanted, &taken);
    }
    for (const auto &mapping : kMappings) {
      if (taken & mapping.event) {
        *signal = mapping.signal;

        // One at a time: what else was taken is put back.
        if (auto rest = taken & ~mapping.event) {
          (void)attentionPost(kCurrentProcess, rest);
        }
        return 0;
      }
    }

    // Woken by something else: its handler runs as any wait's would, and ends this one.
    if (waited && dispatchAttention(mark, false)) {
      return EINTR;
    }

    PortHandle port;
    if (portCreate(&port) != SystemCallError::kSuccess) {
      return ENOMEM;
    }

    auto result = SystemCallError::kSuccess;
    {
      // The set's events whether held or not, since they are what this waits for, beside the
      // ones that interrupt any wait.
      AttentionWatch watch(port);
      bool bound = false;
      if (auto events = wanted & Caught.load()) {
        bound =
            objectWaitAsync(attention(), port, 0, events, kWaitOnce) == SystemCallError::kSuccess;
      }
      PortPacket packet{};
      result = waitOn(port, packet, deadline);
      if (bound) {
        (void)objectWaitCancel(attention(), port, 0);
      }
    }
    drain(port);
    (void)handleClose(port);

    if (result == SystemCallError::kTimedOut) {
      return EAGAIN;
    }
  }
}

bool startAttentionThread() {
  if (ThreadStarted.exchange(true)) {
    return true;
  }
  if (!attention().isValid()) {
    return false;
  }

  pthread_attr_t attributes;
  pthread_attr_init(&attributes);

  // Handlers run on it, so it has a program's stack rather than a minimal one.
  pthread_attr_setstacksize(&attributes, 256 * 1024);

  pthread_t thread;
  auto created = pthread_create(&thread, &attributes, serve, nullptr) == 0;
  pthread_attr_destroy(&attributes);
  if (!created) {
    ThreadStarted.store(false);
    return false;
  }

  pthread_setname_np(thread, "attention");
  pthread_detach(thread);
  return true;
}

long claimAttention(uint32_t events, bool claimed) {
  uint32_t all = 0;
  for (const auto &mapping : kMappings) {
    all |= mapping.event;
  }
  if (events & ~all) {
    return EINVAL;
  }

  pthread_mutex_lock(&ActionLock);
  if (claimed) {
    Claimed.fetch_or(events);
  } else {
    Claimed.fetch_and(~events);
  }
  for (size_t index = 0; index < sizeof(kMappings) / sizeof(kMappings[0]); ++index) {
    if (kMappings[index].event & events) {
      tellLocked(index);
    }
  }
  pthread_mutex_unlock(&ActionLock);
  return 0;
}
} // namespace desktop::base

long __desktop_claimAttention(uint32_t events, int claimed) {
  return desktop::base::claimAttention(events, claimed != 0);
}
