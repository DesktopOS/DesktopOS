/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Attention objects
 *   Desktop Test Suite
 **********************************************************/
// For ppoll().
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "children.h"
#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/process.h>
#include <base/signal.h>
#include <base/stats.h>
#include <base/system/attention.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <chrono>
#include <errno.h>
#include <functional>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <utility>
#include <vector>

extern char **environ;

// A process's attention object: what each action does with a posted event, taking events, watching
// the object, and posting from another process; then the C library's sigaction, sigprocmask,
// kill, interval timers and SIGCHLD built on it. Every scenario runs in a child, since the default
// actions end the process and the suite's own C library keeps actions of its own. See
// kernel/attention.md.
namespace desktop {
int testAttention();
int attentionChild(const char *scenario);

namespace {

int report(const char *what) {
  base::logError("Attention: %s.", what);
  return 1;
}

int expect(SystemCallError error, SystemCallError wanted, const char *what) {
  if (error == wanted) {
    return 0;
  }

  base::logError("Attention: %s returned %d, not %d.", what, static_cast<int>(error),
                 static_cast<int>(wanted));
  return 1;
}

int expectBits(uint32_t found, uint32_t wanted, const char *what) {
  if (found == wanted) {
    return 0;
  }

  base::logError("Attention: %s gave %#x, not %#x.", what, found, wanted);
  return 1;
}

uint64_t deadlineIn(std::chrono::milliseconds delay) {
  return base::systemDeadline(base::deadlineAfter(delay));
}

// Where a child says it has chosen its actions, so its parent posts only after: the file's name
// holds the child's process ID, which the parent reads from its handle.
void readyPath(uint64_t id, char *path, size_t size) {
  snprintf(path, size, "/tmp/attention-ready-%llu", static_cast<unsigned long long>(id));
}

bool markReady() {
  char path[64];
  readyPath(static_cast<uint64_t>(getpid()), path, sizeof(path));
  auto *file = fopen(path, "w");
  if (!file) {
    return false;
  }
  fclose(file);
  return true;
}

bool awaitReady(ProcessHandle child) {
  ObjectInfo info{};
  if (base::objectInfo(child, &info) != SystemCallError::kSuccess) {
    return false;
  }

  char path[64];
  readyPath(info.id, path, sizeof(path));
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (std::chrono::steady_clock::now() < until) {
    if (!access(path, F_OK)) {
      unlink(path);
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

// Waits up to `timeout` for one of `signals` on the calling process's attention object, and
// returns what the packet reported, or zero.
uint32_t awaitAttention(uint32_t signals, std::chrono::milliseconds timeout) {
  AttentionHandle attention;
  if (base::attentionOpen(&attention) != SystemCallError::kSuccess) {
    return 0;
  }

  PortHandle port;
  uint32_t trigger = 0;
  if (base::portCreate(&port) == SystemCallError::kSuccess) {
    if (base::objectWaitAsync(attention, port, 1, signals, kWaitOnce) ==
        SystemCallError::kSuccess) {
      PortPacket packet{};
      size_t count = 1;
      if ((base::portWait(port, &packet, &count, deadlineIn(timeout)) ==
           SystemCallError::kSuccess) &&
          (packet.status == static_cast<int32_t>(SystemCallError::kSuccess))) {
        trigger = packet.signal.trigger;
      }
    }
    base::handleClose(port);
  }
  base::handleClose(attention);
  return trigger;
}

// Takes, watches and refuses, all in one process with every event caught.
int caughtChild() {
  int failures = 0;

  failures +=
      expect(base::attentionPost(kCurrentProcess, 0), SystemCallError::kInvalid, "posting nothing");
  failures += expect(base::attentionPost(kCurrentProcess, kSignalReady), SystemCallError::kInvalid,
                     "posting a bit that is not an event");
  uint32_t taken = 0;
  failures += expect(base::attentionTake(0, &taken), SystemCallError::kInvalid, "taking no events");
  failures += expect(base::attentionSetAction(kSignalInterrupt, static_cast<AttentionAction>(7)),
                     SystemCallError::kInvalid, "an action that does not exist");

  failures += expect(base::attentionSetAction(kSignalAttention, AttentionAction::kCatch),
                     SystemCallError::kSuccess, "catching every event");

  AttentionHandle attention;
  if (base::attentionOpen(&attention) != SystemCallError::kSuccess) {
    return failures + report("attentionOpen failed");
  }

  ObjectInfo info{};
  if ((base::objectInfo(attention, &info) != SystemCallError::kSuccess) ||
      (info.type != ObjectType::kAttention)) {
    failures += report("the handle does not name an attention object");
  }

  // Bound before the post, so the packet is the post's rather than a level report of it.
  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return failures + report("portCreate failed");
  }
  failures += expect(base::objectWaitAsync(attention, port, 1, kSignalAttention, kWaitEdge),
                     SystemCallError::kSuccess, "watching the attention object");

  failures += expect(base::attentionPost(kCurrentProcess, kSignalInterrupt | kSignalWindowChange),
                     SystemCallError::kSuccess, "posting an interrupt and a window change");

  // Posting again before anything is taken adds nothing.
  failures += expect(base::attentionPost(kCurrentProcess, kSignalInterrupt),
                     SystemCallError::kSuccess, "posting the interrupt again");

  PortPacket packet{};
  size_t count = 1;
  if (base::portWait(port, &packet, &count, deadlineIn(std::chrono::seconds(5))) !=
      SystemCallError::kSuccess) {
    failures += report("no packet reported the posted events");
  } else {
    failures += expectBits(packet.signal.trigger, kSignalInterrupt | kSignalWindowChange,
                           "the packet's trigger");
  }

  uint32_t signals = 0;
  (void)base::objectSignals(attention, &signals);
  failures += expectBits(signals, kSignalInterrupt | kSignalWindowChange, "objectSignals");

  failures += expect(base::attentionTake(kSignalInterrupt | kSignalTerminate, &taken),
                     SystemCallError::kSuccess, "taking the interrupt");
  failures += expectBits(taken, kSignalInterrupt, "the first take");
  (void)base::attentionTake(kSignalAttention, &taken);
  failures += expectBits(taken, kSignalWindowChange, "the second take");
  (void)base::attentionTake(kSignalAttention, &taken);
  failures += expectBits(taken, 0, "a take with nothing waiting");

  // Ignoring a waiting event drops it.
  (void)base::attentionPost(kCurrentProcess, kSignalTerminate);
  failures += expect(base::attentionSetAction(kSignalTerminate, AttentionAction::kIgnore),
                     SystemCallError::kSuccess, "ignoring a waiting request to terminate");
  (void)base::attentionTake(kSignalAttention, &taken);
  failures += expectBits(taken, 0, "a take after ignoring");

  base::handleClose(port);
  base::handleClose(attention);
  return failures;
}

int ignoredChild() {
  if (base::attentionSetAction(kSignalInterrupt | kSignalTerminate | kSignalHangUp,
                               AttentionAction::kIgnore) != SystemCallError::kSuccess) {
    return report("ignoring failed");
  }

  // Each would end the process by default.
  (void)base::attentionPost(kCurrentProcess, kSignalInterrupt | kSignalTerminate | kSignalHangUp);

  uint32_t taken = 0;
  (void)base::attentionTake(kSignalAttention, &taken);
  return expectBits(taken, 0, "a take after ignored posts");
}

// Waits for the parent's request to terminate, and reports it in the exit code.
int waitingChild() {
  if (base::attentionSetAction(kSignalTerminate, AttentionAction::kCatch) !=
      SystemCallError::kSuccess) {
    return report("catching failed");
  }
  if (!markReady()) {
    return report("marking the child ready failed");
  }

  if (!(awaitAttention(kSignalTerminate, std::chrono::seconds(30)) & kSignalTerminate)) {
    return report("no request to terminate arrived");
  }

  uint32_t taken = 0;
  (void)base::attentionTake(kSignalTerminate, &taken);
  return (taken == kSignalTerminate) ? 7 : report("the request could not be taken");
}

// Posted to from the parent: refused through a handle without kAttention, then a request to
// terminate the child catches.
int watchWaiting(LaunchedChild &launched) {
  if (!awaitReady(launched.process)) {
    return report("the child never became ready");
  }

  int failures = 0;
  ProcessHandle observer;
  if (base::handleDuplicate(launched.process,
                            HandleRights(ProcessRights::kObserve | ProcessRights::kTerminate),
                            &observer) == SystemCallError::kSuccess) {
    failures += expect(base::attentionPost(observer, kSignalTerminate),
                       SystemCallError::kAccessDenied, "posting without kAttention");
    base::handleClose(observer);
  } else {
    failures += report("duplicating the child's handle failed");
  }

  failures += expect(base::attentionPost(launched.process, kSignalTerminate),
                     SystemCallError::kSuccess, "posting a request to terminate");
  return failures;
}

// Waits for the parent's interrupt, which the default action turns into the end of the process.
int defaultChild() {
  if (!markReady()) {
    return report("marking the child ready failed");
  }
  std::this_thread::sleep_for(std::chrono::seconds(30));
  return report("the interrupt did not end the child");
}

int postWhenReady(LaunchedChild &launched, uint32_t events) {
  if (!awaitReady(launched.process)) {
    return report("the child never became ready");
  }
  return expect(base::attentionPost(launched.process, events), SystemCallError::kSuccess,
                "posting to the child");
}

int watchTerminate(LaunchedChild &launched) { return postWhenReady(launched, kSignalTerminate); }

int watchHangUp(LaunchedChild &launched) { return postWhenReady(launched, kSignalHangUp); }

// Ignored first, then ended.
int watchIgnored(LaunchedChild &launched) {
  auto failures = postWhenReady(launched, kSignalTerminate);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  return failures + expect(base::attentionPost(launched.process, kSignalInterrupt),
                           SystemCallError::kSuccess, "posting an interrupt");
}

int watchDefault(LaunchedChild &launched) {
  if (!awaitReady(launched.process)) {
    return report("the child never became ready");
  }
  return expect(base::attentionPost(launched.process, kSignalInterrupt), SystemCallError::kSuccess,
                "posting an interrupt");
}

// The C library's side: handlers for posted events, run where <base/signal.h> says.
std::atomic<int> Handled = 0;

void count(int) { Handled.fetch_add(1); }

bool handle(int signal, int flags) {
  struct sigaction action{};
  action.sa_handler = count;
  action.sa_flags = flags;
  sigemptyset(&action.sa_mask);
  return sigaction(signal, &action, nullptr) == 0;
}

int expectErrno(long result, int wanted, const char *what) {
  if ((result == -1) && (errno == wanted)) {
    return 0;
  }
  base::logError("Attention: %s returned %ld with errno %d, not -1 with %d.", what, result, errno,
                 wanted);
  return 1;
}

int expectHandled(int wanted, const char *what) {
  if (Handled.load() == wanted) {
    return 0;
  }
  base::logError("Attention: %s ran the handler %d times, not %d.", what, Handled.load(), wanted);
  return 1;
}

// A read of a pipe nothing writes to, ended by the parent's request to terminate.
int readChild() {
  int ends[2];
  if (!handle(SIGTERM, 0) || pipe(ends) || !markReady()) {
    return report("setting up failed");
  }
  char byte = 0;
  auto failures = expectErrno(read(ends[0], &byte, 1), EINTR, "an interrupted read");
  return failures + expectHandled(1, "an interrupted read");
}

// The same with SA_RESTART: the read goes on, and returns what a thread writes once the handler
// has run.
int restartChild() {
  int ends[2];
  if (!handle(SIGTERM, SA_RESTART) || pipe(ends) || !markReady()) {
    return report("setting up failed");
  }
  std::thread writer([&] {
    while (!Handled.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    (void)write(ends[1], "x", 1);
  });
  char byte = 0;
  auto got = read(ends[0], &byte, 1);
  writer.join();
  return ((got == 1) && (byte == 'x')) ? 0 : report("a restarted read did not finish");
}

// A sleep ends early with what was left of it.
int sleepChild() {
  if (!handle(SIGTERM, SA_RESTART) || !markReady()) {
    return report("setting up failed");
  }
  timespec asked{30, 0};
  timespec left{};
  auto failures = expectErrno(nanosleep(&asked, &left), EINTR, "an interrupted sleep");
  if ((left.tv_sec <= 0) || (left.tv_sec >= 30)) {
    failures += report("an interrupted sleep left the wrong time");
  }
  return failures + expectHandled(1, "an interrupted sleep");
}

// poll() and pause() end with EINTR whatever SA_RESTART says.
int pollChild() {
  int ends[2];
  if (!handle(SIGHUP, SA_RESTART) || pipe(ends) || !markReady()) {
    return report("setting up failed");
  }
  pollfd entry{ends[0], POLLIN, 0};
  auto failures = expectErrno(poll(&entry, 1, -1), EINTR, "an interrupted poll");
  failures += expectHandled(1, "an interrupted poll");

  // Posted to itself this time, with the handler already caught, so pause() finds it waiting.
  (void)base::attentionPost(kCurrentProcess, kSignalHangUp);
  failures += expectErrno(pause(), EINTR, "pause");
  return failures + expectHandled(2, "pause");
}

// Ignored, the request to terminate changes nothing; the parent's interrupt then ends the child.
int ignoreChild() {
  if ((signal(SIGTERM, SIG_IGN) == SIG_ERR) || !markReady()) {
    return report("setting up failed");
  }
  std::this_thread::sleep_for(std::chrono::seconds(30));
  return report("the interrupt did not end the child");
}

// Held, a request to terminate waits, even with no handler, which would otherwise end the
// process; released, it runs the handler before sigprocmask returns.
int heldChild() {
  sigset_t terminate;
  sigemptyset(&terminate);
  sigaddset(&terminate, SIGTERM);
  if (sigprocmask(SIG_BLOCK, &terminate, nullptr) || !markReady()) {
    return report("setting up failed");
  }

  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  sigset_t pending;
  for (;;) {
    sigpending(&pending);
    if (sigismember(&pending, SIGTERM) == 1) {
      break;
    }
    if (std::chrono::steady_clock::now() > until) {
      return report("the request to terminate never waited");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  int failures = 0;
  if (!handle(SIGTERM, 0)) {
    return report("installing the handler failed");
  }
  failures += expectHandled(0, "a held request to terminate");
  sigprocmask(SIG_UNBLOCK, &terminate, nullptr);
  failures += expectHandled(1, "a released request to terminate");

  // raise() of a held signal waits for its release too.
  sigset_t interrupt;
  sigemptyset(&interrupt);
  sigaddset(&interrupt, SIGINT);
  if (!handle(SIGINT, 0)) {
    return failures + report("installing the interrupt handler failed");
  }
  sigprocmask(SIG_BLOCK, &interrupt, nullptr);
  raise(SIGINT);
  failures += expectHandled(1, "a raised, held interrupt");
  sigprocmask(SIG_UNBLOCK, &interrupt, nullptr);
  return failures + expectHandled(2, "a raised interrupt once released");
}

// What a handler sees of the mask, and leaves of it.
std::atomic<bool> HeldItsMask = false;

// Holds every signal and returns without releasing them, as zsh's handler does when it only
// queues the signal it was given: the mask held during the handler is the kernel's to put back.
void holdEverything(int) {
  sigset_t during;
  sigprocmask(SIG_SETMASK, nullptr, &during);
  HeldItsMask = (sigismember(&during, SIGHUP) == 1) && (sigismember(&during, SIGTERM) == 1);
  sigset_t all;
  sigfillset(&all);
  sigprocmask(SIG_BLOCK, &all, nullptr);
  Handled.fetch_add(1);
}

// A handler runs with sa_mask and its own signal held, and the mask comes back afterward, whether
// the handler ran at a blocking call or from raise().
int maskChild() {
  struct sigaction action{};
  action.sa_handler = holdEverything;
  sigemptyset(&action.sa_mask);
  sigaddset(&action.sa_mask, SIGTERM);
  if (sigaction(SIGHUP, &action, nullptr)) {
    return report("installing the handler failed");
  }

  int failures = 0;
  auto unchanged = [&failures](const char *what) {
    sigset_t now;
    sigprocmask(SIG_SETMASK, nullptr, &now);
    if (sigismember(&now, SIGINT) == 1 || sigismember(&now, SIGHUP) == 1) {
      failures += report(what);
    }
    if (!HeldItsMask.exchange(false)) {
      failures += report("a handler ran without its own signal and sa_mask held");
    }
  };

  (void)base::attentionPost(kCurrentProcess, kSignalHangUp);
  failures += expectErrno(pause(), EINTR, "pause");
  failures += expectHandled(1, "a hang-up at pause");
  unchanged("a handler's mask outlived it at a blocking call");

  raise(SIGHUP);
  failures += expectHandled(2, "a raised hang-up");
  unchanged("a handler's mask outlived it after raise");

  // sigsuspend releasing one that is already waiting returns once its handler has run, rather than
  // waiting for another: what zsh does each time a child ends while it holds SIGCHLD.
  sigset_t hangUp;
  sigemptyset(&hangUp);
  sigaddset(&hangUp, SIGHUP);
  sigprocmask(SIG_BLOCK, &hangUp, nullptr);
  (void)base::attentionPost(kCurrentProcess, kSignalHangUp);
  sigset_t none;
  sigemptyset(&none);
  failures += expectErrno(sigsuspend(&none), EINTR, "sigsuspend releasing a waiting hang-up");
  failures += expectHandled(3, "sigsuspend releasing a waiting hang-up");
  (void)HeldItsMask.exchange(false);

  // As do the waits for descriptors that take a mask, which a server learns that a child has ended
  // by. Each would time out otherwise.
  auto set = epoll_create1(0);
  epoll_event event{};
  constexpr timespec kLimit{5, 0};
  const std::pair<const char *, std::function<int()>> waits[] = {
      {"ppoll releasing a waiting hang-up", [&] { return ppoll(nullptr, 0, &kLimit, &none); }},
      {"pselect releasing a waiting hang-up",
       [&] { return pselect(0, nullptr, nullptr, nullptr, &kLimit, &none); }},
      {"epoll_pwait releasing a waiting hang-up",
       [&] { return epoll_pwait(set, &event, 1, 5000, &none); }},
  };
  auto handled = 3;
  for (const auto &[what, wait] : waits) {
    (void)base::attentionPost(kCurrentProcess, kSignalHangUp);
    failures += expectErrno(wait(), EINTR, what);
    failures += expectHandled(++handled, what);
    (void)HeldItsMask.exchange(false);
  }
  close(set);
  sigprocmask(SIG_UNBLOCK, &hangUp, nullptr);
  return failures;
}

// sigwait() takes a held request to terminate without a handler.
int sigwaitChild() {
  sigset_t terminate;
  sigemptyset(&terminate);
  sigaddset(&terminate, SIGTERM);
  if (sigprocmask(SIG_BLOCK, &terminate, nullptr) || !markReady()) {
    return report("setting up failed");
  }
  int taken = 0;
  if (sigwait(&terminate, &taken) || (taken != SIGTERM)) {
    return report("sigwait did not take the request to terminate");
  }
  return 0;
}

// With the attention thread, a handler runs while the program only spins.
int threadChild() {
  if (!handle(SIGINT, 0) || !base::startAttentionThread() || !markReady()) {
    return report("setting up failed");
  }
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (!Handled.load() && (std::chrono::steady_clock::now() < until)) {
  }
  return expectHandled(1, "the attention thread");
}

// kill() reaches the children posix_spawn started; waitpid() is interruptible.
int killChild() {
  int failures = 0;

  // The Loader created this process, so its parent is the Loader, which it did not start and so
  // does not signal.
  failures += expectErrno(kill(getppid(), SIGTERM), EPERM, "killing the Loader");
  failures += expectErrno(kill(-1, SIGTERM), EPERM, "killing every process");

  const char *arguments[] = {base::programPath(), "--attention=default", nullptr};
  pid_t child = 0;
  if (posix_spawn(&child, arguments[0], nullptr, nullptr, const_cast<char **>(arguments),
                  environ)) {
    return failures + report("starting a child failed");
  }
  if (kill(child, 0)) {
    failures += report("kill with no signal failed");
  }
  failures += expectErrno(kill(child, SIGUSR1), EINVAL, "killing with a signal it cannot post");

  // A handled request to terminate, posted by this process to itself from another thread, ends the
  // wait for the child.
  if (!handle(SIGTERM, 0)) {
    return failures + report("installing the handler failed");
  }
  std::thread poster([] {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    (void)base::attentionPost(kCurrentProcess, kSignalTerminate);
  });
  int status = 0;
  failures += expectErrno(waitpid(child, &status, 0), EINTR, "an interrupted waitpid");
  poster.join();

  if (kill(child, SIGTERM)) {
    failures += report("killing the child failed");
  }
  if ((waitpid(child, &status, 0) != child) || !WIFSIGNALED(status) ||
      (WTERMSIG(status) != SIGTERM)) {
    failures += report("the child was not reported as ended by SIGTERM");
  }

  // Collected, it is gone.
  failures += expectErrno(kill(child, 0), ESRCH, "killing a child already collected");

  // The child may have said it was ready, which nothing here waited for.
  char path[64];
  readyPath(static_cast<uint64_t>(child), path, sizeof(path));
  unlink(path);
  return failures;
}

// kill() stops and resumes a child; waitpid() reports each once to a caller that asks, SIGCHLD
// arrives for each, and the negated ID of a child, its process group, names it too.
int stopChild() {
  const char *arguments[] = {base::programPath(), "--attention=default", nullptr};
  pid_t child = 0;
  if (posix_spawn(&child, arguments[0], nullptr, nullptr, const_cast<char **>(arguments),
                  environ)) {
    return report("starting a child failed");
  }

  sigset_t changed;
  sigemptyset(&changed);
  sigaddset(&changed, SIGCHLD);
  sigprocmask(SIG_BLOCK, &changed, nullptr);
  auto told = [](const char *what) {
    sigset_t pending;
    sigpending(&pending);
    if (sigismember(&pending, SIGCHLD) != 1) {
      return report(what);
    }
    int taken = 0;
    sigset_t child;
    sigemptyset(&child);
    sigaddset(&child, SIGCHLD);
    (void)sigwait(&child, &taken);
    return 0;
  };

  int failures = 0;
  int status = 0;
  if (kill(-child, SIGTSTP)) {
    failures += report("stopping the child through its process group failed");
  }
  failures += told("SIGCHLD did not arrive for a stopped child");
  if ((waitpid(child, &status, WNOHANG) != 0) ||
      (waitpid(child, &status, WNOHANG | WUNTRACED) != child) || !WIFSTOPPED(status) ||
      (WSTOPSIG(status) != SIGTSTP)) {
    failures += report("the stop was not reported once to WUNTRACED alone");
  }
  if (waitpid(child, &status, WNOHANG | WUNTRACED) != 0) {
    failures += report("the stop was reported twice");
  }

  if (kill(child, SIGCONT)) {
    failures += report("continuing the child failed");
  }
  failures += told("SIGCHLD did not arrive for a continued child");
  if ((waitpid(-1, &status, WNOHANG | WCONTINUED) != child) || !WIFCONTINUED(status)) {
    failures += report("the child was not reported as continued");
  }

  if (kill(child, SIGTERM) || (waitpid(child, &status, 0) != child) || !WIFSIGNALED(status) ||
      (WTERMSIG(status) != SIGTERM)) {
    failures += report("the continued child did not end with SIGTERM");
  }
  sigprocmask(SIG_UNBLOCK, &changed, nullptr);

  char path[64];
  readyPath(static_cast<uint64_t>(child), path, sizeof(path));
  unlink(path);
  return failures;
}

// An alarm with no handler ends the process with SIGALRM's status, whatever it is doing.
int alarmDefaultChild() {
  itimerval soon{};
  soon.it_value.tv_usec = 50000;
  if (setitimer(ITIMER_REAL, &soon, nullptr)) {
    return report("arming the timer failed");
  }
  std::this_thread::sleep_for(std::chrono::seconds(30));
  return report("the alarm did not end the process");
}

// A caught alarm ends pause() and repeats with its interval; getitimer and a new setting report
// what is left. The processor-time timers are refused rather than left silent.
int alarmChild() {
  int failures = 0;
  if (!handle(SIGALRM, 0)) {
    return report("installing the handler failed");
  }

  itimerval repeating{};
  repeating.it_value.tv_usec = 50000;
  repeating.it_interval.tv_usec = 50000;
  if (setitimer(ITIMER_REAL, &repeating, nullptr)) {
    return report("arming the timer failed");
  }

  itimerval left{};
  if (getitimer(ITIMER_REAL, &left) || (left.it_interval.tv_usec != 50000) ||
      (!left.it_value.tv_sec && !left.it_value.tv_usec)) {
    failures += report("getitimer did not report the armed timer");
  }

  failures += expectErrno(pause(), EINTR, "pause ended by an alarm");
  failures += expectHandled(1, "an alarm");
  failures += expectErrno(pause(), EINTR, "pause ended by the alarm's next period");
  failures += expectHandled(2, "a repeated alarm");

  itimerval stopped{};
  itimerval previous{};
  if (setitimer(ITIMER_REAL, &stopped, &previous) || (previous.it_interval.tv_usec != 50000)) {
    failures += report("disarming did not report the previous setting");
  }
  if (alarm(0)) {
    failures += report("alarm reported a disarmed timer as running");
  }

  failures +=
      expectErrno(setitimer(ITIMER_PROF, &repeating, nullptr), ENOSYS, "arming a profiling timer");

  // Nothing sends SIGUSR1, so waiting only for it is refused rather than endless: EINVAL, not
  // the EAGAIN of a wait that ran out. sigwait returns the error rather than setting errno.
  sigset_t user;
  sigemptyset(&user);
  sigaddset(&user, SIGUSR1);
  timespec now{};
  failures += expectErrno(sigtimedwait(&user, nullptr, &now), EINVAL, "waiting only for SIGUSR1");
  int taken = 0;
  if (auto error = sigwait(&user, &taken); error != EINVAL) {
    base::logError("Attention: sigwait for SIGUSR1 returned %d, not EINVAL.", error);
    ++failures;
  }
  if (setitimer(ITIMER_VIRTUAL, &stopped, nullptr)) {
    failures += report("disarming a processor-time timer failed");
  }
  return failures;
}

// SIGCHLD reports a posix_spawn child's end, ending pause() however soon the child ended; the
// handler then collects it. SIGKILL cannot be caught.
int childChild() {
  int failures = 0;
  struct sigaction catching{};
  catching.sa_handler = count;
  failures += expectErrno(sigaction(SIGKILL, &catching, nullptr), EINVAL, "catching SIGKILL");

  if (!handle(SIGCHLD, 0)) {
    return failures + report("installing the handler failed");
  }

  const char *arguments[] = {base::programPath(), "--attention=window", nullptr};
  pid_t child = 0;
  if (posix_spawn(&child, arguments[0], nullptr, nullptr, const_cast<char **>(arguments),
                  environ)) {
    return failures + report("starting a child failed");
  }

  failures += expectErrno(pause(), EINTR, "pause ended by a child's end");
  failures += expectHandled(1, "a child's end");

  int status = -1;
  if ((waitpid(child, &status, WNOHANG) != child) || !WIFEXITED(status) || WEXITSTATUS(status)) {
    failures += report("the reported child could not be collected");
  }
  return failures;
}
// A child that exits at once, for the scenarios that only wait for children.
bool spawnChild(pid_t &child) {
  const char *arguments[] = {base::programPath(), "--attention=window", nullptr};
  return !posix_spawn(&child, arguments[0], nullptr, nullptr, const_cast<char **>(arguments),
                      environ);
}

// Ignoring SIGCHLD, or catching it with SA_NOCLDWAIT, leaves no child to collect: waiting for one
// lasts until it ends and fails with ECHILD, and waiting for any lasts until none is left. The
// default collects again.
int childReleasedChild() {
  int failures = 0;
  struct sigaction ignoring{};
  ignoring.sa_handler = SIG_IGN;
  if (sigaction(SIGCHLD, &ignoring, nullptr)) {
    return report("ignoring SIGCHLD failed");
  }

  pid_t first = 0;
  pid_t second = 0;
  if (!spawnChild(first)) {
    return report("starting a child failed");
  }
  int status = -1;
  failures += expectErrno(waitpid(first, &status, 0), ECHILD, "waiting for an uncollected child");
  if (!spawnChild(first) || !spawnChild(second)) {
    return failures + report("starting two children failed");
  }
  failures += expectErrno(waitpid(-1, &status, 0), ECHILD, "waiting for any uncollected child");
  failures += expectErrno(kill(second, 0), ESRCH, "signalling a released child");

  if (!handle(SIGCHLD, SA_NOCLDWAIT) || !spawnChild(first)) {
    return failures + report("starting a child with SA_NOCLDWAIT failed");
  }
  failures += expectErrno(pause(), EINTR, "pause ended by an uncollected child's end");
  failures += expectHandled(1, "an uncollected child's end");
  failures +=
      expectErrno(waitpid(first, &status, WNOHANG), ECHILD, "collecting an uncollected child");

  struct sigaction restoring{};
  restoring.sa_handler = SIG_DFL;
  if (sigaction(SIGCHLD, &restoring, nullptr) || !spawnChild(first)) {
    return failures + report("starting a child with the default action failed");
  }
  if ((waitpid(first, &status, 0) != first) || !WIFEXITED(status) || WEXITSTATUS(status)) {
    failures += report("a child was not collected once SIGCHLD had its default again");
  }
  return failures;
}

// Python raises KeyboardInterrupt for kill(SIGINT) in a sleep, which is a blocking call, and in a
// loop that makes none, which only the attention thread ports/python/main.c starts can reach.
int interruptsPython() {
  static constexpr const char *kScripts[] = {
      "import time\n"
      "try:\n"
      "    open('/tmp/attention-python', 'w').close()\n"
      "    time.sleep(30)\n"
      "except KeyboardInterrupt:\n"
      "    raise SystemExit(0)\n"
      "raise SystemExit(2)\n",
      "import time\n"
      "try:\n"
      "    open('/tmp/attention-python', 'w').close()\n"
      "    end = time.monotonic() + 30\n"
      "    while time.monotonic() < end:\n"
      "        pass\n"
      "except KeyboardInterrupt:\n"
      "    raise SystemExit(0)\n"
      "raise SystemExit(2)\n",
  };

  int failures = 0;
  for (const auto *script : kScripts) {
    unlink("/tmp/attention-python");
    const char *arguments[] = {"python", "-c", script, nullptr};
    pid_t child = 0;
    if (posix_spawn(&child, "/Desktop/Tools/python", nullptr, nullptr,
                    const_cast<char **>(arguments), environ)) {
      failures += report("starting Python failed");
      continue;
    }

    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (access("/tmp/attention-python", F_OK) && (std::chrono::steady_clock::now() < until)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    unlink("/tmp/attention-python");
    if (kill(child, SIGINT)) {
      failures += report("interrupting Python failed");
    }

    int status = -1;
    if ((waitpid(child, &status, 0) != child) || !WIFEXITED(status) || WEXITSTATUS(status)) {
      base::logError("Attention: Python did not raise KeyboardInterrupt for SIGINT (%d) in:\n%s",
                     status, script);
      ++failures;
    }
  }
  return failures;
}
} // namespace

int attentionChild(const char *scenario) {
  if (!strcmp(scenario, "interrupt")) {
    (void)base::attentionPost(kCurrentProcess, kSignalInterrupt);
    return report("an interrupt did not end the process");
  }
  if (!strcmp(scenario, "terminate")) {
    (void)base::attentionPost(kCurrentProcess, kSignalTerminate);
    return report("a request to terminate did not end the process");
  }
  if (!strcmp(scenario, "hang-up")) {
    (void)base::attentionPost(kCurrentProcess, kSignalHangUp);
    return report("a hang-up did not end the process");
  }
  if (!strcmp(scenario, "window")) {
    // Dropped by default, so nothing waits to be taken either.
    (void)base::attentionPost(kCurrentProcess, kSignalWindowChange);
    uint32_t taken = 0;
    (void)base::attentionTake(kSignalAttention, &taken);
    return expectBits(taken, 0, "a take after a default window change");
  }
  if (!strcmp(scenario, "reset")) {
    // A caught interrupt not yet taken takes the default once the default is restored.
    (void)base::attentionSetAction(kSignalInterrupt, AttentionAction::kCatch);
    (void)base::attentionPost(kCurrentProcess, kSignalInterrupt);
    (void)base::attentionSetAction(kSignalInterrupt, AttentionAction::kDefault);
    return report("restoring the default left a waiting interrupt");
  }
  if (!strcmp(scenario, "caught")) {
    return caughtChild();
  }
  if (!strcmp(scenario, "ignored")) {
    return ignoredChild();
  }
  if (!strcmp(scenario, "waiting")) {
    return waitingChild();
  }
  if (!strcmp(scenario, "default")) {
    return defaultChild();
  }

  struct Scenario {
    const char *name;
    int (*run)();
  };
  static constexpr Scenario kLibrary[] = {
      {"read", readChild},
      {"restart", restartChild},
      {"sleep", sleepChild},
      {"poll", pollChild},
      {"ignore", ignoreChild},
      {"held", heldChild},
      {"mask", maskChild},
      {"sigwait", sigwaitChild},
      {"thread", threadChild},
      {"kill", killChild},
      {"stop", stopChild},
      {"alarm", alarmChild},
      {"alarm-default", alarmDefaultChild},
      {"child", childChild},
      {"child-released", childReleasedChild},
  };
  for (const auto &entry : kLibrary) {
    if (!strcmp(scenario, entry.name)) {
      return entry.run();
    }
  }

  return report("unknown scenario");
}

namespace {
// The child's process ID, once it is ready, or zero.
pid_t readyId(LaunchedChild &launched) {
  ObjectInfo described{};
  if (!awaitReady(launched.process) ||
      (base::objectInfo(launched.process, &described) != SystemCallError::kSuccess)) {
    return 0;
  }
  return static_cast<pid_t>(described.id);
}

// kill() of a program this process did not start through posix_spawn, as these children are
// launched, asks the Loader, since this process was given loader:signal
// (library/loader.md#ending-a-chosen-program). Zero only asks, a signal with no attention event is
// refused, and a request to terminate takes the child's default.
int watchKillTerminate(LaunchedChild &launched) {
  auto id = readyId(launched);
  if (!id) {
    return report("the child never became ready");
  }
  int failures = 0;
  if (kill(id, 0)) {
    failures += report("asking whether a program could be signalled failed");
  }
  failures += expectErrno(kill(id, SIGUSR1), EINVAL, "signalling a program with SIGUSR1");
  failures += expectErrno(kill(id, SIGSTOP), EINVAL, "stopping a program not a child");
  if (kill(id, SIGTERM)) {
    failures += report("asking a program to terminate failed");
  }
  return failures;
}

// SIGKILL ends it outright, as the Loader does for it.
int watchKillEnd(LaunchedChild &launched) {
  auto id = readyId(launched);
  if (!id) {
    return report("the child never became ready");
  }
  return kill(id, SIGKILL) ? report("ending a program failed") : 0;
}

// An essential program is refused, since its end would restart the machine, and an identity
// naming no process is not there.
int killEssential() {
  int failures = 0;
  std::vector<stats::Process> processes;
  pid_t essential = 0;
  if (stats::readProcesses(processes)) {
    for (const auto &process : processes) {
      if (process.name == "DesktopFs") {
        essential = static_cast<pid_t>(process.id);
      }
    }
  }
  if (!essential) {
    return report("DesktopFs was not listed");
  }
  failures += expectErrno(kill(essential, 0), EPERM, "asking to signal an essential program");
  failures += expectErrno(kill(essential, SIGTERM), EPERM, "ending an essential program");
  failures += expectErrno(kill(0x7ffffff0, SIGTERM), ESRCH, "signalling no process");
  return failures;
}
} // namespace

int testAttention() {
  int failures = 0;
  failures += runTestSuiteChild("--attention=interrupt", kInterruptExitCode, {}, {});
  failures += runTestSuiteChild("--attention=terminate", kTerminateExitCode, {}, {});
  failures += runTestSuiteChild("--attention=hang-up", kHangUpExitCode, {}, {});
  failures += runTestSuiteChild("--attention=window", 0, {}, {});
  failures += runTestSuiteChild("--attention=reset", kInterruptExitCode, {}, {});
  failures += runTestSuiteChild("--attention=caught", 0, {}, {});
  failures += runTestSuiteChild("--attention=ignored", 0, {}, {});
  failures += runTestSuiteChild("--attention=waiting", 7, {}, watchWaiting);
  failures += runTestSuiteChild("--attention=default", kInterruptExitCode, {}, watchDefault);

  // Each ended by the parent's request to terminate, which the child catches, except where said.
  failures += runTestSuiteChild("--attention=read", 0, {}, watchTerminate);
  failures += runTestSuiteChild("--attention=restart", 0, {}, watchTerminate);
  failures += runTestSuiteChild("--attention=sleep", 0, {}, watchTerminate);
  failures += runTestSuiteChild("--attention=poll", 0, {}, watchHangUp);
  failures += runTestSuiteChild("--attention=ignore", kInterruptExitCode, {}, watchIgnored);
  failures += runTestSuiteChild("--attention=held", 0, {}, watchTerminate);
  failures += runTestSuiteChild("--attention=mask", 0, {}, {});
  failures += runTestSuiteChild("--attention=sigwait", 0, {}, watchTerminate);
  failures += runTestSuiteChild("--attention=thread", 0, {}, watchDefault);
  failures += runTestSuiteChild("--attention=kill", 0, {}, {});
  failures += runTestSuiteChild("--attention=stop", 0, {}, {});
  failures += runTestSuiteChild("--attention=alarm", 0, {}, {});
  failures += runTestSuiteChild("--attention=alarm-default", kAlarmExitCode, {}, {});
  failures += runTestSuiteChild("--attention=child", 0, {}, {});
  failures += runTestSuiteChild("--attention=child-released", 0, {}, {});
  failures += runTestSuiteChild("--attention=default", kTerminateExitCode, {}, watchKillTerminate);
  failures += runTestSuiteChild("--attention=default", signalledExitCode(kSignalNumberKill), {},
                                watchKillEnd);
  failures += killEssential();
  failures += interruptsPython();
  return failures;
}
} // namespace desktop
