/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   C library system dependencies
 *   Desktop Base Library
 **********************************************************/
#include "hostname.h"
#include "users.h"

#include <abi-bits/errno.h>
#include <abi-bits/vm-flags.h>
#include <atomic>
#include <base/files.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/niceness.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/readiness.h>
#include <base/signal.h>
#include <base/spawn.h>
#include <base/system/attention.h>
#include <base/system/debug.h>
#include <base/system/event.h>
#include <base/system/exception.h>
#include <base/system/futex.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/process.h>
#include <base/system/random.h>
#include <base/system/system.h>
#include <base/system/thread.h>
#include <base/system/time.h>
#include <base/system/vmar.h>
#include <bits/ensure.h>
#include <errno.h>
#include <fcntl.h>
#include <frg/vector.hpp>
#include <limits.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/allocator.hpp>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/exchange.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <tcb.h>
#include <termios.h>
#include <unistd.h>

// mlibc's system dependencies. Each is called through mlibc::sysdep<Tag> and returns zero or a
// positive errno, never setting errno itself (mlibc does that from the return value). Results come
// back through out parameters.
//
// The system calls have the same shape: SystemCallError is an errno and results are out parameters,
// so most of these are a cast and a pointer passed down. That is why common-include/base/system
// uses mlibc's error numbers.
//
// Calls are fully qualified because this file is inside namespace mlibc, where unqualified names
// would find mlibc's own first.
namespace {

using desktop::SystemCallError;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

int errorOf(SystemCallError error) { return static_cast<int>(error); }

// Ends the process as one `signal` ended, which waitpid() reports with WIFSIGNALED (see
// signalledExitCode in <base/system/process.h>).
[[noreturn]] void endBySignal(int signal) {
  desktop::base::processExit(desktop::signalledExitCode(signal));
}

// Signals whose default action is to do nothing. The rest default to ending the program, which is
// what Kill does for an unhandled signal.
// The stop signals are among them for a process raising one at itself: only the process that
// started one can stop it (see signalChild in <base/spawn.h>), so there is nothing that could
// resume it, which is when POSIX discards a stop too.
bool ignoredByDefault(int signal) {
  switch (signal) {
  case SIGCHLD:
  case SIGCONT:
  case SIGURG:
  case SIGWINCH:
  case SIGSTOP:
  case SIGTSTP:
  case SIGTTIN:
  case SIGTTOU:
    return true;
  default:
    return false;
  }
}

// The page permissions for an mmap or mprotect protection. Write alone is read/write: POSIX
// requires it to be accepted and lets the memory be readable too, as it is on Linux and the BSDs,
// and JIT compilers such as Quake3e's map their code that way before mprotect makes it executable.
// Every other combination MemoryPermissions cannot represent, execute without read and unknown bits
// among them, is refused.
bool permissionsOf(int protection, desktop::MemoryPermissions &permissions) {
  switch (protection) {
  case PROT_NONE:
    permissions = desktop::MemoryPermissions::kNoAccess;
    return true;
  case PROT_READ:
    permissions = desktop::MemoryPermissions::kRead;
    return true;
  case PROT_WRITE:
  case PROT_READ | PROT_WRITE:
    permissions = desktop::MemoryPermissions::kReadWrite;
    return true;
  case PROT_READ | PROT_EXEC:
    permissions = desktop::MemoryPermissions::kReadExecute;
    return true;
  case PROT_READ | PROT_WRITE | PROT_EXEC:
    permissions = desktop::MemoryPermissions::kReadWriteExecute;
    return true;
  default:
    return false;
  }
}
} // namespace

namespace mlibc {

// A trap rather than an exit, so the process ends as a crash the crash reporter records. A failed
// stack protector check is one of the ways here (mlibc's __stack_chk_fail), and a smashed stack is
// not something to report as an ordinary exit status.
void Sysdeps<LibcPanic>::operator()() {
  constexpr const char kPanic[] = "!!! mlibc panic !!!";
  desktop::base::logToPort(desktop::base::LogLevel::kFatal, desktop::base::logTag(), kPanic,
                           sizeof(kPanic) - 1);
  __builtin_trap();
}

void Sysdeps<LibcLog>::operator()(const char *message) {
  // Straight to the debug port rather than through Write and whatever the descriptor is: this is
  // mlibc reporting on itself, which is a log line (see services/output.md), and it runs from
  // panics and the allocator, where calling into the RPC stack is the least trustworthy option.
  //
  // Formatted like every other line, since a panic that does not name the program cannot be acted
  // on. logToPort applies no filter, so everything mlibc prints appears. A warning, since most of
  // it is mlibc noting what it does not fully support; a panic's reason comes through here too, and
  // the panic's own line above follows it as fatal.
  desktop::base::logToPort(desktop::base::LogLevel::kWarning, desktop::base::logTag(), message,
                           strlen(message));
}

// Ends the whole process, not just the calling thread. This is where exit() ends up, including
// returning from main, and a process running on with its C library shut down could do nothing
// useful.
void Sysdeps<Exit>::operator()(int status) { desktop::base::processExit(status); }

pid_t Sysdeps<GetPid>::operator()() {
  desktop::ObjectInfo self;
  if (failed(desktop::base::objectInfo(desktop::kCurrentProcess, &self))) {
    sysdep<LibcPanic>();
  }
  return static_cast<pid_t>(self.id);
}

pid_t Sysdeps<GetPpid>::operator()() {
  desktop::ObjectInfo self;
  if (failed(desktop::base::objectInfo(desktop::kCurrentProcess, &self))) {
    sysdep<LibcPanic>();
  }
  return static_cast<pid_t>(self.process.parentId);
}

// The one user and its group, as /etc/passwd and /etc/group name them (users.cpp). Not zero: a
// program that finds itself root acts as root, restoring owners, warning, or assuming it may write
// whatever it finds, and nothing here is.
constexpr uid_t kUser = 1000;
constexpr gid_t kGroup = 1000;

uid_t Sysdeps<GetUid>::operator()() { return kUser; }
uid_t Sysdeps<GetEuid>::operator()() { return kUser; }
gid_t Sysdeps<GetGid>::operator()() { return kGroup; }
gid_t Sysdeps<GetEgid>::operator()() { return kGroup; }

int Sysdeps<GetResuid>::operator()(uid_t *real, uid_t *effective, uid_t *saved) {
  *real = *effective = *saved = kUser;
  return 0;
}

int Sysdeps<GetResgid>::operator()(gid_t *real, gid_t *effective, gid_t *saved) {
  *real = *effective = *saved = kGroup;
  return 0;
}

// Setting an ID succeeds when it is already the process's, as it does for an unprivileged process
// on Unix, so a program that drops privileges it does not have, as zsh does when `privileged` is
// turned off, carries on. Any other ID is refused with EPERM: there is no other user to become.
// -1 leaves an ID as it is, in the forms that take several.
namespace {
template <typename Id> bool ownId(Id id, Id own) {
  return (id == own) || (id == static_cast<Id>(-1));
}

template <typename Id, typename... Ids> int setIds(Id own, Ids... ids) {
  return (ownId(static_cast<Id>(ids), own) && ...) ? 0 : EPERM;
}
} // namespace

int Sysdeps<SetUid>::operator()(uid_t id) { return (id == kUser) ? 0 : EPERM; }
int Sysdeps<SetEuid>::operator()(uid_t id) { return (id == kUser) ? 0 : EPERM; }
int Sysdeps<SetReuid>::operator()(uid_t real, uid_t effective) {
  return setIds(kUser, real, effective);
}

int Sysdeps<SetResuid>::operator()(uid_t real, uid_t effective, uid_t saved) {
  return setIds(kUser, real, effective, saved);
}

int Sysdeps<SetGid>::operator()(gid_t id) { return (id == kGroup) ? 0 : EPERM; }
int Sysdeps<SetEgid>::operator()(gid_t id) { return (id == kGroup) ? 0 : EPERM; }
int Sysdeps<SetRegid>::operator()(gid_t real, gid_t effective) {
  return setIds(kGroup, real, effective);
}

int Sysdeps<SetResgid>::operator()(gid_t real, gid_t effective, gid_t saved) {
  return setIds(kGroup, real, effective, saved);
}

// There is one group, every process's own (see GetGid), so none has a supplementary group.
int Sysdeps<GetGroups>::operator()(size_t, gid_t *, int *count) {
  *count = 0;
  return 0;
}

// The network settings' host name; see hostname.h.
int Sysdeps<GetHostname>::operator()(char *buffer, size_t size) {
  char name[sizeof(desktop::base::PublishedRegion::host)];
  mlibc::systemHostName(name);
  if (size <= strlen(name)) {
    return ENAMETOOLONG;
  }
  strcpy(buffer, name);
  return 0;
}

// The user name; see users.h.
int Sysdeps<GetLoginR>::operator()(char *buffer, size_t size) {
  char name[sizeof(desktop::base::PublishedRegion::user)];
  mlibc::systemUserName(name);
  if (size <= strlen(name)) {
    return ERANGE;
  }
  strcpy(buffer, name);
  return 0;
}

int Sysdeps<GetPgid>::operator()(pid_t pid, pid_t *group) {
  *group = pid ? pid : sysdep<GetPid>();
  return 0;
}

int Sysdeps<SetPgid>::operator()(pid_t, pid_t) { return 0; }

void Sysdeps<Yield>::operator()() { desktop::base::threadYield(); }

namespace {

// The niceness of a process's own level, which is always one a process can be given; see
// <base/niceness.h>.
int niceOf(uint8_t level) {
  int nice = 0;
  desktop::base::niceOfLevel(level, nice);
  return nice;
}

// The process `which` and `who` name, as a handle the caller closes unless it is kCurrentProcess:
// this process, or a child it started and has not collected, since a process ID is not a handle
// (see Kill below). Each process is its own process group, as getpgid reports. PRIO_USER names
// every process of the one user, which reaches beyond those, so it finds none.
int priorityTarget(int which, id_t who, desktop::ProcessHandle &process) {
  if ((which != PRIO_PROCESS) && (which != PRIO_PGRP) && (which != PRIO_USER)) {
    return EINVAL;
  }
  if (which == PRIO_USER) {
    return ESRCH;
  }

  if (!who || (static_cast<pid_t>(who) == sysdep<GetPid>())) {
    process = desktop::kCurrentProcess;
    return 0;
  }

  const auto *spawn = desktop::base::spawnOperations();
  return (spawn && spawn->child) ? spawn->child(static_cast<uint64_t>(who), &process) : ESRCH;
}

void releaseTarget(desktop::ProcessHandle process) {
  if (process != desktop::kCurrentProcess) {
    desktop::base::handleClose(process);
  }
}

int levelOf(desktop::ProcessHandle process, uint8_t &level) {
  desktop::ObjectInfo described;
  if (failed(desktop::base::objectInfo(process, &described))) {
    return ESRCH;
  }
  level = described.process.priority;
  return 0;
}

// Raising a process above normal, or itself at all, takes a right no program is given: EACCES, as
// an unprivileged setpriority() is refused.
int setLevel(desktop::ProcessHandle process, desktop::ProcessPriority level) {
  auto result = desktop::base::processSetPriority(process, level, desktop::SystemHandle());
  switch (result) {
  case desktop::SystemCallError::kSuccess:
    return 0;
  case desktop::SystemCallError::kAccessDenied:
    return EACCES;
  default:
    return ESRCH;
  }
}
} // namespace

// mlibc's getpriority() returns what this leaves in `value` whether or not it fails, so a failure
// leaves -1 there, which POSIX has it return.
int Sysdeps<GetPriority>::operator()(int which, id_t who, int *value) {
  *value = -1;
  desktop::ProcessHandle process;
  if (auto error = priorityTarget(which, who, process)) {
    return error;
  }

  uint8_t level = 0;
  auto error = levelOf(process, level);
  releaseTarget(process);
  if (!error) {
    *value = niceOf(level);
  }
  return error;
}

int Sysdeps<SetPriority>::operator()(int which, id_t who, int prio) {
  desktop::ProcessHandle process;
  if (auto error = priorityTarget(which, who, process)) {
    return error;
  }

  auto error = setLevel(process, desktop::base::levelOfNice(prio));
  releaseTarget(process);
  return error;
}

// nice() is EPERM where setpriority() is EACCES, as POSIX has them.
int Sysdeps<Nice>::operator()(int increment, int *value) {
  uint8_t level = 0;
  if (auto error = levelOf(desktop::kCurrentProcess, level)) {
    return error;
  }

  // Clamped first, so a huge increment cannot overflow.
  increment = (increment < -40) ? -40 : ((increment > 40) ? 40 : increment);
  auto error =
      setLevel(desktop::kCurrentProcess, desktop::base::levelOfNice(niceOf(level) + increment));
  if (error) {
    return (error == EACCES) ? EPERM : error;
  }
  if ((error = levelOf(desktop::kCurrentProcess, level))) {
    return error;
  }
  *value = niceOf(level);
  return 0;
}

namespace {

// Microseconds the calling process's threads have run, or the calling thread's, including the
// caller's current quantum (ProcessInfo and ThreadInfo in <base/system/process.h> and
// <base/system/thread.h>).
uint64_t processorMicroseconds(bool thread) {
  desktop::ObjectInfo self;
  auto result = thread ? desktop::base::objectInfo(desktop::kCurrentThread, &self)
                       : desktop::base::objectInfo(desktop::kCurrentProcess, &self);
  if (failed(result)) {
    sysdep<LibcPanic>();
  }
  return thread ? self.thread.processorMicroseconds : self.process.processorMicroseconds;
}

// Processor time, all of it reported as user time: the kernel charges a thread for its whole
// quantum, system calls and interrupts included, so there is no user/system split to report.
// Nothing else in struct rusage is counted.
void usageOf(uint64_t microseconds, struct rusage &usage) {
  usage = {};
  usage.ru_utime.tv_sec = static_cast<time_t>(microseconds / 1000000);
  usage.ru_utime.tv_usec = static_cast<suseconds_t>(microseconds % 1000000);
}
} // namespace

// The calling process's processor time, or that of the children it has collected (see
// collectedChildrenMicroseconds in <base/spawn.h>).
int Sysdeps<GetRusage>::operator()(int scope, struct rusage *usage) {
  switch (scope) {
  case RUSAGE_SELF:
    usageOf(processorMicroseconds(false), *usage);
    return 0;
  case RUSAGE_CHILDREN:
    usageOf(desktop::base::collectedChildrenMicroseconds(), *usage);
    return 0;
  default:
    return EINVAL;
  }
}

// waitpid() for children started by library/base-cpp/spawn.cpp.
//
// By the child's own ID, or -1 for whichever child of this process ends first (xargs waits that
// way). Each child is its own process group, so zero and negative group IDs name no child.
//
// Each child is collected once; waiting again returns ECHILD rather than waiting forever for an
// exit that already happened.
int Sysdeps<Waitpid>::operator()(pid_t pid, int *status, int flags, struct rusage *usage,
                                 pid_t *ended) {
  if ((pid <= 0) && (pid != -1)) {
    return ECHILD;
  }

  // WUNTRACED and WCONTINUED report a child this process stopped or resumed with kill(); see
  // signalChild in <base/spawn.h>.
  if (flags & ~(WNOHANG | WUNTRACED | WCONTINUED)) {
    return EINVAL;
  }

  const auto *spawn = desktop::base::spawnOperations();
  if (!spawn || !spawn->wait) {
    return ENOSYS;
  }

  uint64_t endedId = 0;
  int code = 0;
  uint64_t used = 0;
  // Zero is waitFor's "any child".
  const uint64_t id = (pid == -1) ? 0 : static_cast<uint64_t>(pid);
  if (auto error = desktop::base::interruptible(
          true, [&] { return spawn->wait(id, flags, &endedId, &code, &used); })) {
    return error;
  }

  // wait4()'s: the collected child's processor time, as getrusage() reports a process's.
  if (usage) {
    usageOf(used, *usage);
  }
  if (status) {
    *status = code;
  }

  *ended = static_cast<pid_t>(endedId);
  return 0;
}

int Sysdeps<Pipe>::operator()(int *descriptors, int flags) {
  // O_CLOEXEC is accepted and ignored: nothing execs, so it describes the existing behavior.
  if (flags & ~(O_CLOEXEC | O_NONBLOCK)) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files || !files->pipe || !files->setStatusFlags) {
    return ENOSYS;
  }
  if (auto error = files->pipe(descriptors)) {
    return error;
  }
  if (flags & O_NONBLOCK) {
    (void)files->setStatusFlags(descriptors[0], O_NONBLOCK);
    (void)files->setStatusFlags(descriptors[1], O_NONBLOCK);
  }
  return 0;
}

namespace {

// The signals to bind for one poll() entry: the readiness bits its events name, plus those that end
// every wait because the other side has gone.
uint32_t pollMask(short events) {
  uint32_t wanted = 0;
  if (events & POLLIN) {
    wanted |= desktop::base::kReadinessReadable;
  }
  if (events & POLLOUT) {
    wanted |= desktop::base::kReadinessWritable;
  }
  return desktop::base::readinessSignals(wanted);
}

// revents from a source's signals (see readinessOf). POLLHUP is reported whether or not it was
// asked for, as POSIX requires.
short pollEvents(short events, uint32_t signals) {
  auto bits = desktop::base::readinessOf(signals);
  short revents = 0;
  if ((events & POLLIN) && (bits & desktop::base::kReadinessReadable)) {
    revents |= POLLIN;
  }
  if ((events & POLLOUT) && (bits & desktop::base::kReadinessWritable)) {
    revents |= POLLOUT;
  }
  if (bits & desktop::base::kReadinessHangup) {
    revents |= POLLHUP;
  }
  return revents;
}

// The entries of one poll() call that have events to wait on. The handles are the call's own (see
// FileOperations::readinessSource), so another thread closing a descriptor cannot change what this
// waits on. Closing them is also what ends their bindings.
class PollWatch {
public:
  PollWatch(struct pollfd *fds, nfds_t count) : fds_(fds), count_(count) {}

  PollWatch(const PollWatch &) = delete;
  PollWatch &operator=(const PollWatch &) = delete;

  ~PollWatch() {
    for (nfds_t index = 0; index < count_; ++index) {
      if (events_ && events_[index].isValid()) {
        (void)desktop::base::handleClose(events_[index]);
      }
    }

    // Cancelled before the port is drained, so its packet, if any, is among those taken.
    attention_.cancel();

    // Closing a source with a binding queues one last packet for it. A port closed with packets
    // still queued keeps itself and their bindings alive, so take them all first.
    if (port_.isValid()) {
      desktop::PortPacket packets[16];
      size_t taken = 16;
      while ((desktop::base::portWait(port_, packets, &taken, 0) == SystemCallError::kSuccess) &&
             taken) {
        taken = 16;
      }
      (void)desktop::base::handleClose(port_);
    }

    if (events_ != inline_) {
      getAllocator().free(events_);
    }
  }

  // Gets each descriptor's source and fills revents for those ready now. Returns an errno.
  int start(const desktop::base::FileOperations &files, int *readyCount) {
    if (count_ > kInline) {
      events_ =
          static_cast<desktop::Handle *>(getAllocator().allocate(sizeof(desktop::Handle) * count_));
      if (!events_) {
        return ENOMEM;
      }
    } else {
      events_ = inline_;
    }
    for (nfds_t index = 0; index < count_; ++index) {
      new (&events_[index]) desktop::Handle();
    }

    *readyCount = 0;
    for (nfds_t index = 0; index < count_; ++index) {
      auto &entry = fds_[index];
      entry.revents = 0;
      if (entry.fd < 0) {
        continue;
      }

      auto error = files.readinessSource(entry.fd, &events_[index]);
      if (error == EBADF) {
        entry.revents = POLLNVAL;
      } else if (error == ENOMEM || error == EMFILE) {
        return error;
      } else if (error) {
        // A descriptor whose readiness cannot be learned, such as a standard stream given no
        // channel or one whose server does not answer for its readiness, is reported in its own
        // entry: poll() fails only for itself, never for one descriptor's state.
        entry.revents = POLLERR;
      } else if (!events_[index].isValid()) {
        // Always ready.
        entry.revents = entry.events & (POLLIN | POLLOUT);
      } else {
        watching_ = true;
      }

      if (entry.revents) {
        ++*readyCount;
      }
    }

    return 0;
  }

  // Whether any entry has an event to wait on.
  bool watching() const { return watching_; }

  // Reads every watched source's signals and fills revents. Returns the number of ready entries,
  // counting those already ready without an event, or a negative errno.
  int check() {
    int readyCount = 0;
    for (nfds_t index = 0; index < count_; ++index) {
      auto &entry = fds_[index];
      if (events_[index].isValid()) {
        uint32_t bits = 0;
        if (auto error = desktop::base::objectSignals(events_[index], &bits);
            error != SystemCallError::kSuccess) {
          return -static_cast<int>(error);
        }
        entry.revents = pollEvents(entry.events, bits);
      }

      if (entry.revents) {
        ++readyCount;
      }
    }
    return readyCount;
  }

  // Binds every watched source to a port of this call's own. One already ready reports at once, so
  // a change between check() and this is not lost.
  int bind() {
    if (auto error = desktop::base::portCreate(&port_); error != SystemCallError::kSuccess) {
      return static_cast<int>(error);
    }

    for (nfds_t index = 0; index < count_; ++index) {
      if (!events_[index].isValid()) {
        continue;
      }
      auto error = desktop::base::objectWaitAsync(events_[index], port_, index,
                                                  pollMask(fds_[index].events), 0);

      // Nothing asked for that the source can raise, such as POLLOUT on an epoll descriptor, which
      // is only ever readable: that entry never becomes ready.
      if ((error != SystemCallError::kSuccess) && (error != SystemCallError::kInvalid)) {
        return static_cast<int>(error);
      }
    }
    watchAttention();
    return 0;
  }

  // Watches for a caught attention event beside the sources, again after one reported.
  void watchAttention() { attention_.watch(port_); }

  // Waits for any bound source to report, or until the deadline passes. Returns false when it has.
  // `interrupted` says an attention event reported.
  bool wait(uint64_t deadline, int *error, bool *interrupted) {
    desktop::PortPacket packets[16];
    size_t taken = 16;
    auto waited = desktop::base::portWait(port_, packets, &taken, deadline);
    if (waited == SystemCallError::kTimedOut) {
      return false;
    }
    if (waited != SystemCallError::kSuccess) {
      *error = static_cast<int>(waited);
    }
    for (size_t index = 0; index < taken; ++index) {
      if (desktop::base::AttentionWatch::reports(packets[index])) {
        *interrupted = true;
      }
    }
    return true;
  }

private:
  // Calls with few descriptors, which is nearly all of them, need no allocation.
  static constexpr nfds_t kInline = 16;

  struct pollfd *fds_;
  nfds_t count_;
  desktop::Handle inline_[kInline];
  desktop::Handle *events_ = nullptr;
  desktop::PortHandle port_;
  desktop::base::AttentionWatch attention_;
  bool watching_ = false;
};

// A duration of whole seconds and nanoseconds within the second, in nanoseconds, saturating at
// kDeadlineNever: a wait too long to count lasts forever, which it would come to anyway.
uint64_t nanosecondsOf(uint64_t seconds, uint64_t nanoseconds) {
  if (seconds > (desktop::kDeadlineNever - nanoseconds) / 1000000000) {
    return desktop::kDeadlineNever;
  }

  return seconds * 1000000000 + nanoseconds;
}

// The deadline `nanoseconds` from now, saturating at kDeadlineNever. Returns an errno.
int deadlineAfter(uint64_t nanoseconds, uint64_t *deadline) {
  uint64_t now = 0;
  if (auto result = desktop::base::clockGet(desktop::Clock::kMonotonic, &now); failed(result)) {
    return errorOf(result);
  }

  *deadline =
      (nanoseconds > desktop::kDeadlineNever - now) ? desktop::kDeadlineNever : now + nanoseconds;
  return 0;
}

// How long a call given `timeout` waits, in nanoseconds: kDeadlineNever for none. Returns an errno.
int waitOf(const struct timespec *timeout, uint64_t *nanoseconds) {
  if (!timeout) {
    *nanoseconds = desktop::kDeadlineNever;
    return 0;
  }
  if ((timeout->tv_sec < 0) || (timeout->tv_nsec < 0) || (timeout->tv_nsec >= 1000000000l)) {
    return EINVAL;
  }
  *nanoseconds = nanosecondsOf(static_cast<uint64_t>(timeout->tv_sec),
                               static_cast<uint64_t>(timeout->tv_nsec));
  return 0;
}

// poll(): every descriptor that can be not ready reports through an event end or, for an epoll
// descriptor, a port, so waiting is one portWait on a port of this call's own with each source
// bound to it. Nothing here sleeps and checks again: the thread blocks until a source changes or
// the timeout passes. See services/files.md and <base/readiness.h>.
//
// The descriptor table lock is not held while waiting: the sources are this call's own handles.
//
// `nanoseconds` is how long to wait: zero to only look, and kDeadlineNever for no timeout.
int pollFor(struct pollfd *fds, nfds_t count, uint64_t nanoseconds, int *numEvents) {
  const auto *files = desktop::base::fileOperations();
  if (!files || !files->readinessSource) {
    return ENOSYS;
  }

  uint64_t deadline = desktop::kDeadlineNever;
  if (nanoseconds && (nanoseconds != desktop::kDeadlineNever)) {
    if (auto error = deadlineAfter(nanoseconds, &deadline)) {
      return error;
    }
  }

  PollWatch watch(fds, count);
  int readyCount = 0;
  if (auto error = watch.start(*files, &readyCount)) {
    return error;
  }

  // Ready now, or asked not to wait: either answers without a port.
  if (watch.watching()) {
    readyCount = watch.check();
    if (readyCount < 0) {
      return -readyCount;
    }
  }
  if (readyCount || !nanoseconds) {
    *numEvents = readyCount;
    return 0;
  }

  // With nothing bound, the port only times the wait: poll() of no descriptors is a sleep.
  if (auto error = watch.bind()) {
    return error;
  }

  // A packet says a source changed, which may be back by the time it is read, so readiness is read
  // again after each and the wait resumes until the same deadline. A caught attention event runs
  // its handler, which ends the call with EINTR whatever its SA_RESTART, as POSIX has poll().
  auto mark = desktop::base::attentionMark();
  while (true) {
    int error = 0;
    bool interrupted = false;
    if (!watch.wait(deadline, &error, &interrupted)) {
      *numEvents = 0;
      return 0;
    }
    if (error) {
      return error;
    }
    if (interrupted) {
      if (desktop::base::dispatchAttention(mark, false)) {
        return EINTR;
      }
      watch.watchAttention();
    }

    readyCount = watch.check();
    if (readyCount < 0) {
      return -readyCount;
    }
    if (readyCount) {
      *numEvents = readyCount;
      return 0;
    }
  }
}

// Runs `wait`, which returns an errno, with `mask` as the calling thread's held signals (see
// <base/signal.h>). Setting it runs the handler of a caught signal it releases that was already
// waiting, and that ends the call with EINTR as one caught while it waits does: what the handler
// noted would otherwise not be looked at until something else ended the wait.
template <typename Wait> int holding(const sigset_t *mask, Wait wait) {
  auto mark = desktop::base::attentionMark();
  sigset_t held{};
  (void)desktop::base::holdSignals(SIG_SETMASK, mask, &held);
  auto handled = desktop::base::attentionMark().handled != mark.handled;
  auto error = handled ? EINTR : wait();
  (void)desktop::base::holdSignals(SIG_SETMASK, &held, nullptr);
  return error;
}

// pollFor() with `mask`, if there is one, held for the wait.
int pollHolding(struct pollfd *fds, nfds_t count, uint64_t nanoseconds, const sigset_t *mask,
                int *numEvents) {
  if (!mask) {
    return pollFor(fds, count, nanoseconds, numEvents);
  }
  return holding(mask, [&] { return pollFor(fds, count, nanoseconds, numEvents); });
}
} // namespace

int Sysdeps<Poll>::operator()(struct pollfd *fds, nfds_t count, int timeout, int *numEvents) {
  if (timeout < -1) {
    return EINVAL;
  }
  auto nanoseconds =
      (timeout < 0) ? desktop::kDeadlineNever : static_cast<uint64_t>(timeout) * 1000000;
  return pollFor(fds, count, nanoseconds, numEvents);
}

int Sysdeps<Ppoll>::operator()(struct pollfd *fds, nfds_t count, const struct timespec *timeout,
                               const sigset_t *mask, int *numEvents) {
  uint64_t nanoseconds = 0;
  if (auto error = waitOf(timeout, &nanoseconds)) {
    return error;
  }
  return pollHolding(fds, count, nanoseconds, mask, numEvents);
}

// select(): poll() with descriptors given as bitmaps rather than a list.
//
// Implemented on pollHolding(), which holds the waiting, timeout and readiness logic in one loop;
// this only converts between the two forms.
int Sysdeps<Pselect>::operator()(int count, fd_set *readSet, fd_set *writeSet, fd_set *exceptSet,
                                 const struct timespec *timeout, const sigset_t *mask,
                                 int *numEvents) {
  if ((count < 0) || (count > FD_SETSIZE)) {
    return EINVAL;
  }

  // One entry per descriptor in any of the sets. Bounded by FD_SETSIZE, what an fd_set can hold.
  struct pollfd entries[FD_SETSIZE];
  int descriptors[FD_SETSIZE];
  nfds_t used = 0;

  for (int descriptor = 0; descriptor < count; ++descriptor) {
    short events = 0;
    if (readSet && FD_ISSET(descriptor, readSet)) {
      events |= POLLIN;
    }
    if (writeSet && FD_ISSET(descriptor, writeSet)) {
      events |= POLLOUT;
    }

    // No file here reports exceptions, so a descriptor only in the exception set never fires. It
    // must still exist, which POLLNVAL below checks.
    if (!events && !(exceptSet && FD_ISSET(descriptor, exceptSet))) {
      continue;
    }

    entries[used] = {.fd = descriptor, .events = events, .revents = 0};
    descriptors[used] = descriptor;
    ++used;
  }

  uint64_t nanoseconds = 0;
  if (auto error = waitOf(timeout, &nanoseconds)) {
    return error;
  }

  int polled = 0;
  auto polledError = pollHolding(entries, used, nanoseconds, mask, &polled);
  if (polledError) {
    return polledError;
  }

  // Built separately rather than cleared in place: select reports by leaving only ready descriptors
  // set, and the caller's sets are both input and output.
  fd_set readReady;
  fd_set writeReady;
  fd_set exceptReady;
  FD_ZERO(&readReady);
  FD_ZERO(&writeReady);
  FD_ZERO(&exceptReady);

  int ready = 0;
  for (nfds_t index = 0; index < used; ++index) {
    auto revents = entries[index].revents;
    auto descriptor = descriptors[index];
    bool counted = false;

    // For select, POLLHUP and POLLERR count as readable: the caller must read to learn the
    // descriptor ended.
    if (readSet && FD_ISSET(descriptor, readSet) && (revents & (POLLIN | POLLHUP | POLLERR))) {
      FD_SET(descriptor, &readReady);
      counted = true;
    }
    if (writeSet && FD_ISSET(descriptor, writeSet) && (revents & (POLLOUT | POLLERR))) {
      FD_SET(descriptor, &writeReady);
      counted = true;
    }

    // An invalid descriptor is an error for select rather than a per-descriptor report, the one
    // real difference between the calls.
    if (revents & POLLNVAL) {
      return EBADF;
    }

    if (counted) {
      ++ready;
    }
  }

  if (readSet) {
    *readSet = readReady;
  }
  if (writeSet) {
    *writeSet = writeReady;
  }
  if (exceptSet) {
    *exceptSet = exceptReady;
  }

  *numEvents = ready;
  return 0;
}

// epoll: a watch set in the descriptor table, whose registrations stay bound to its port between
// waits, where poll() binds every descriptor on each call. See services/files.md#watch-sets.
//
// EPOLL_CLOEXEC is accepted and ignored: nothing execs.
int Sysdeps<EpollCreate>::operator()(int flags, int *fd) {
  if (flags & ~EPOLL_CLOEXEC) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files || !files->watchSetCreate) {
    return ENOSYS;
  }
  return files->watchSetCreate(fd);
}

// eventfd: a counter in the descriptor table. See services/files.md#event-counters.
int Sysdeps<EventfdCreate>::operator()(unsigned int initval, int flags, int *fd) {
  const auto *files = desktop::base::fileOperations();
  if (!files || !files->counter) {
    return ENOSYS;
  }
  return files->counter(initval, flags, fd);
}

int Sysdeps<EpollCtl>::operator()(int epfd, int mode, int fd, struct epoll_event *ev) {
  const auto *files = desktop::base::fileOperations();
  if (!files || !files->watchSetControl) {
    return ENOSYS;
  }
  return files->watchSetControl(epfd, mode, fd, ev);
}

// The signal mask is held for the wait, as pselect's is. A caught attention event ends the wait
// with EINTR once its handler has run, whatever its SA_RESTART, as on Linux.
int Sysdeps<EpollPwait>::operator()(int epfd, struct epoll_event *ev, int n, int timeout,
                                    const sigset_t *mask, int *raised) {
  if (n <= 0) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files || !files->watchSetWait) {
    return ENOSYS;
  }

  // Any negative timeout waits without limit, as on Linux, and zero only looks.
  uint64_t deadline = desktop::kDeadlineNever;
  if (!timeout) {
    deadline = 0;
  } else if (timeout > 0) {
    if (auto error = deadlineAfter(static_cast<uint64_t>(timeout) * 1000000, &deadline)) {
      return error;
    }
  }

  auto wait = [&] {
    return desktop::base::interruptible(
        false, [&] { return files->watchSetWait(epfd, ev, n, deadline, raised); });
  };
  return mask ? holding(mask, wait) : wait();
}

// sysconf() values the system knows better than mlibc's table.
//
// EINVAL means "no answer" to mlibc, which then uses its static table. So this answers the few
// values the kernel knows and leaves the rest.
//
// Without it mlibc reports one processor, and logs a warning for every call.
int Sysdeps<Sysconf>::operator()(int number, long *result) {
  switch (number) {
  case _SC_NPROCESSORS_CONF:
  case _SC_NPROCESSORS_ONLN: {
    // The full array, because the count written is capped at the capacity: asking about one
    // processor would report one.
    desktop::SystemProcessorInfo processors[desktop::kMaxProcessorInfoCount];
    uint64_t upMicroseconds = 0;
    size_t reported = desktop::kMaxProcessorInfoCount;
    auto queried = desktop::base::systemProcessorInfo(processors, &reported, &upMicroseconds);
    if (failed(queried)) {
      return errorOf(queried);
    }

    *result = static_cast<long>(reported);
    return 0;
  }

  case _SC_OPEN_MAX: {
    // RLIMIT_NOFILE's soft limit, as POSIX defines it; mlibc's table has OPEN_MAX, a constant.
    struct rlimit limit;
    if (auto error = sysdep<GetRlimit>(RLIMIT_NOFILE, &limit)) {
      return error;
    }
    *result = static_cast<long>(limit.rlim_cur);
    return 0;
  }

  case _SC_ARG_MAX:
    // A child's arguments and environment travel to the Loader in one launch message, which the
    // kernel caps at 65536 bytes. Cap'n Proto spends a pointer and up to seven bytes of padding on
    // each string beyond what POSIX counts, so half the cap leaves room for that and the rest of
    // the request. mlibc's table says 2 MB, which xargs and find -exec + would fill into launches
    // that fail.
    *result = 32768;
    return 0;

  case _SC_CLK_TCK:
    // The unit of times(). The kernel counts in microseconds (getMonotonicTicks and the uptimes),
    // so this is the real rate; mlibc's table has a placeholder and logs a warning per call, which
    // Python's process_time() triggers on every call.
    *result = 1000000;
    return 0;

  case _SC_PHYS_PAGES:
  case _SC_AVPHYS_PAGES: {
    desktop::SystemMemoryInfo memory{};
    auto queried = desktop::base::systemMemoryInfo(&memory);
    if (failed(queried)) {
      return errorOf(queried);
    }

    *result = static_cast<long>((number == _SC_PHYS_PAGES) ? memory.totalPages : memory.freePages);
    return 0;
  }

  default:
    return EINVAL;
  }
}

// Resource limits. Only RLIMIT_NOFILE is enforced, by the descriptor table. The rest report what
// the system does without a limit: no core files, a first-thread stack of the size the loader gave
// it, no way to raise a priority, and nothing else bounded. setrlimit takes any request that
// changes nothing, refuses to raise a hard limit with EPERM as an unprivileged process is refused
// elsewhere, and refuses to lower one with EINVAL, rather than report a limit that would not hold.
// Limits are per process and a child starts with the defaults. See library/README.md#the-c-library.
namespace {

int unenforcedLimit(int resource, struct rlimit *limit) {
  switch (resource) {
  case RLIMIT_CORE:
  case RLIMIT_NICE:
  case RLIMIT_RTPRIO:
    *limit = {0, 0};
    return 0;

  case RLIMIT_STACK: {
    auto stack = desktop::base::initialStack();
    rlim_t size = stack.size ? static_cast<rlim_t>(stack.size) : RLIM_INFINITY;
    *limit = {size, size};
    return 0;
  }

  case RLIMIT_CPU:
  case RLIMIT_FSIZE:
  case RLIMIT_DATA:
  case RLIMIT_RSS:
  case RLIMIT_NPROC:
  case RLIMIT_MEMLOCK:
  case RLIMIT_AS:
  case RLIMIT_LOCKS:
  case RLIMIT_SIGPENDING:
  case RLIMIT_MSGQUEUE:
  case RLIMIT_RTTIME:
    *limit = {RLIM_INFINITY, RLIM_INFINITY};
    return 0;

  default:
    return EINVAL;
  }
}
} // namespace

int Sysdeps<GetRlimit>::operator()(int resource, struct rlimit *limit) {
  if (resource != RLIMIT_NOFILE) {
    return unenforcedLimit(resource, limit);
  }

  const auto *files = desktop::base::fileOperations();
  if (!files || !files->descriptorLimits) {
    return ENOSYS;
  }

  uint64_t soft = 0;
  uint64_t hard = 0;
  if (auto error = files->descriptorLimits(&soft, &hard)) {
    return error;
  }
  *limit = {static_cast<rlim_t>(soft), static_cast<rlim_t>(hard)};
  return 0;
}

int Sysdeps<SetRlimit>::operator()(int resource, const struct rlimit *limit) {
  if (limit->rlim_cur > limit->rlim_max) {
    return EINVAL;
  }

  if (resource == RLIMIT_NOFILE) {
    const auto *files = desktop::base::fileOperations();
    if (!files || !files->setDescriptorLimits) {
      return ENOSYS;
    }
    return files->setDescriptorLimits(limit->rlim_cur, limit->rlim_max);
  }

  struct rlimit current;
  if (auto error = unenforcedLimit(resource, &current)) {
    return error;
  }
  if (limit->rlim_max > current.rlim_max) {
    return EPERM;
  }
  if ((limit->rlim_cur != current.rlim_cur) || (limit->rlim_max != current.rlim_max)) {
    return EINVAL;
  }
  return 0;
}

// The calling thread's held signals, which decide which attention signals its blocking calls take;
// see <base/signal.h>. pthread_sigmask comes here too, since the mask is already per thread.
int Sysdeps<Sigprocmask>::operator()(int how, const sigset_t *set, sigset_t *oldMask) {
  return desktop::base::holdSignals(how, set, oldMask);
}

int Sysdeps<Sigsuspend>::operator()(const sigset_t *set) {
  return desktop::base::suspendForSignal(set);
}

int Sysdeps<Pause>::operator()() { return desktop::base::suspendForSignal(nullptr); }

int Sysdeps<Sigpending>::operator()(sigset_t *set) {
  desktop::base::pendingSignals(set);
  return 0;
}

namespace {
std::atomic<bool> UnwaitableWarned = false;
} // namespace

// sigtimedwait, sigwaitinfo and sigwait: takes a waiting attention signal in the set without
// running its handler. A null timeout waits for good.
int Sysdeps<Sigtimedwait>::operator()(const sigset_t *__restrict set, siginfo_t *__restrict info,
                                      const struct timespec *__restrict timeout, int *signal) {
  uint64_t deadline = desktop::kDeadlineNever;
  if (timeout) {
    if ((timeout->tv_sec < 0) || (timeout->tv_nsec < 0) || (timeout->tv_nsec >= 1000000000l)) {
      return EINVAL;
    }
    if (auto error = deadlineAfter(nanosecondsOf(static_cast<uint64_t>(timeout->tv_sec),
                                                 static_cast<uint64_t>(timeout->tv_nsec)),
                                   &deadline)) {
      return error;
    }
  }

  // Only the attention signals ever wait to be taken: any other is handled or takes its default as
  // it is raised. Waiting for none of them would wait forever, or until the deadline, in silence.
  bool waitable = false;
  for (int candidate = 1; candidate < NSIG; ++candidate) {
    if ((sigismember(set, candidate) == 1) && desktop::base::attentionEventOf(candidate)) {
      waitable = true;
      break;
    }
  }
  if (!waitable) {
    if (!UnwaitableWarned.exchange(true)) {
      desktop::base::logWarning("sigwait refused: none of the signals waited for can arrive here "
                                "(kernel/attention.md).");
    }
    return EINVAL;
  }

  if (auto error = desktop::base::awaitSignal(set, deadline, signal)) {
    return error;
  }
  if (info) {
    *info = {};
    info->si_signo = *signal;
    info->si_code = SI_USER;
  }
  return 0;
}

// In microseconds, the rate _SC_CLK_TCK reports. As with getrusage(), processor time is all user
// time, and the children's is what this process has collected. The return value is the monotonic
// clock, which POSIX leaves free to start anywhere.
int Sysdeps<Times>::operator()(struct tms *times, clock_t *elapsed) {
  uint64_t now = 0;
  if (failed(desktop::base::clockGet(desktop::Clock::kMonotonic, &now))) {
    return EINVAL;
  }

  *times = {};
  times->tms_utime = static_cast<clock_t>(processorMicroseconds(false));
  times->tms_cutime = static_cast<clock_t>(desktop::base::collectedChildrenMicroseconds());
  *elapsed = static_cast<clock_t>(now / 1000);
  return 0;
}

int Sysdeps<Uname>::operator()(struct utsname *name) {
  *name = {};
  strcpy(name->sysname, "DesktopOS");
  char host[sizeof(desktop::base::PublishedRegion::host)];
  mlibc::systemHostName(host);
  static_assert(sizeof(host) <= sizeof(name->nodename));
  strcpy(name->nodename, host);
  // The release the build is, or follows (building.md#releases); /etc/os-release names the same.
  strcpy(name->release, DESKTOP_VERSION);
  strcpy(name->version, "DesktopOS " DESKTOP_VERSION);
#if defined(__x86_64__)
  strcpy(name->machine, "x86_64");
#elif defined(__aarch64__)
  strcpy(name->machine, "aarch64");
#else
  strcpy(name->machine, "unknown");
#endif
  return 0;
}

int Sysdeps<Write>::operator()(int fd, const void *buffer, size_t size, ssize_t *written) {
  const auto *files = desktop::base::fileOperations();

  if (files) {
    long moved = 0;
    auto error =
        desktop::base::interruptible(true, [&] { return files->write(fd, buffer, size, &moved); });
    if (!error) {
      *written = static_cast<ssize_t>(moved);
    }

    return error;
  }

  // No file library is linked, so there is no descriptor table or terminal. The debug port is what
  // remains; such a program's output can only end up in the log.
  //
  // A local count because mlibc uses ssize_t and the call size_t.
  size_t count = 0;
  auto result = desktop::base::debugWrite(buffer, size, &count);

  if (failed(result)) {
    return errorOf(result);
  }

  *written = static_cast<ssize_t>(count);
  return 0;
}

int Sysdeps<Writev>::operator()(int fd, const struct iovec *vectors, int count, ssize_t *written) {
  if (count < 0) {
    return EINVAL;
  }

  // Totaled before writing anything: writev() is one operation, and a total that overflows the
  // return value must not leave earlier vectors written.
  size_t total = 0;
  for (int index = 0; index < count; ++index) {
    if (vectors[index].iov_len > static_cast<size_t>(SSIZE_MAX) - total) {
      return EINVAL;
    }
    total += vectors[index].iov_len;
  }

  // Gathered into one buffer rather than written per vector: each write is a round trip to whoever
  // serves the descriptor, and a caller with many short vectors (toybox's yes(1) passes 256 of six
  // bytes) would make one pipe write into hundreds. All of it at once when it fits in memory, so
  // an O_APPEND writev is one append, as POSIX has it, and not one per 4 KB.
  if (total > 4096) {
    if (auto *whole = static_cast<char *>(malloc(total))) {
      size_t at = 0;
      for (int index = 0; index < count; ++index) {
        memcpy(whole + at, vectors[index].iov_base, vectors[index].iov_len);
        at += vectors[index].iov_len;
      }
      auto error = sysdep<Write>(fd, whole, total, written);
      free(whole);
      return error;
    }
  }

  char gathered[4096];
  size_t filled = 0;
  *written = 0;

  for (int index = 0; index < count; ++index) {
    const auto *source = static_cast<const char *>(vectors[index].iov_base);
    auto remaining = vectors[index].iov_len;

    // At least one pass even for an empty vector, so buffered data is still written.
    do {
      auto room = sizeof(gathered) - filled;
      auto taken = (remaining < room) ? remaining : room;
      if (taken) {
        memcpy(gathered + filled, source, taken);
        filled += taken;
        source += taken;
        remaining -= taken;
      }

      if (filled && ((filled == sizeof(gathered)) || ((index + 1 == count) && !remaining))) {
        ssize_t moved = 0;
        if (auto error = sysdep<Write>(fd, gathered, filled, &moved)) {
          // POSIX reports bytes already written rather than an error found afterwards.
          return *written ? 0 : error;
        }

        *written += moved;

        // The operation stops at a short write; later data was never offered.
        if (static_cast<size_t>(moved) < filled) {
          return 0;
        }

        filled = 0;
      }
    } while (remaining);
  }

  return 0;
}

int Sysdeps<Isatty>::operator()(int fd) {
  const auto *files = desktop::base::fileOperations();

  if (!files) {
    // The fallback debug port is not seekable and is written a line at a time, so reporting it as a
    // terminal makes stdio line buffer instead of holding output until exit.
    return ((fd == 1) || (fd == 2)) ? 0 : ENOTTY;
  }

  desktop::base::FileInformation information;
  if (auto error = files->measure(fd, nullptr, true, &information)) {
    return error;
  }

  return (information.kind == desktop::base::FileKind::kCharacter) ? 0 : ENOTTY;
}

int Sysdeps<TcbSet>::operator()(void *pointer) {
  // mlibc passes the control block, not the thread pointer. Which one the register holds depends on
  // the architecture (the same address for TLS variant II; sizeof(Tcb) past it minus the reserved
  // header for variant I), decided in arch/<cpu_family>/tcb.h.
  auto result =
      desktop::base::threadSetPointer(desktop::base::threadPointerFor(static_cast<Tcb *>(pointer)));

  if (failed(result)) {
    return errorOf(result);
  }

  if (static_cast<Tcb *>(pointer)->tid) {
    allocatorThreadInit();
  }
  return 0;
}

int Sysdeps<AnonAllocate>::operator()(size_t size, void **pointer) {
  // The kernel provides zeroed pages, as mlibc requires: the thread control block, dynamic thread
  // vector and .tbss are allocated here and read before being written. Pages are produced on first
  // touch, zeroed either way.
  uintptr_t start = 0;
  auto result = desktop::base::allocate(0, size, desktop::MemoryPermissions::kReadWrite, &start);
  if (failed(result)) {
    return errorOf(result);
  }

  *pointer = reinterpret_cast<void *>(start);
  return 0;
}

int Sysdeps<AnonFree>::operator()(void *pointer, size_t size) {
  auto result = desktop::base::release(reinterpret_cast<uintptr_t>(pointer), size);

  return failed(result) ? errorOf(result) : 0;
}

// A request for anonymous memory as mmap makes it.
//
// POSIX lets mprotect give a private mapping any protection, so the ceiling is read/write whatever
// the mapping starts with, and PROT_NONE memory can be opened later. Execute is not part of the
// ceiling: it is decided when mprotect asks for it (library/loader.md#executable-memory).
static desktop::VmarAllocRequest anonymousRequest(desktop::VmarHandle vmar, uintptr_t start,
                                                  size_t size,
                                                  desktop::MemoryPermissions permissions,
                                                  uint32_t options) {
  desktop::VmarAllocRequest request{};
  request.vmar = vmar;
  request.requestedStart = start;
  request.size = size;
  request.protection = permissions;
  request.maximumProtection = desktop::MemoryPermissions::kReadWrite;
  request.options = options;
  return request;
}

// Maps a file descriptor's pages. `offset` is relative to the file, and the pageset window is added
// to it: boot archive files are windows onto one shared pageset.
namespace {

// Writable shared file mappings, each with a hidden duplicate of the descriptor it was made from
// (FileOperations::duplicateHidden): msync reaches a file only through a descriptor, and the
// program may close or replace its own while the mapping lives. A read-only shared mapping cannot
// be made writable (see mapFile), so it never has anything to write and is not recorded.
struct SharedFileMapping {
  uintptr_t start;
  uintptr_t end;
  int file;
};

struct SharedFileMappings {
  FutexLock lock;
  frg::vector<SharedFileMapping, MemoryAllocator> mappings{getAllocator()};
};

mlibc::lazy_eternal<SharedFileMappings> sharedFileMappings;

void rememberSharedFileMapping(uintptr_t start, uintptr_t end, int file) {
  auto &state = sharedFileMappings.get();
  frg::unique_lock guard{state.lock};
  state.mappings.push({start, end, file});
}

// Drops what [start, end) covers of the recorded mappings, once it is unmapped or replaced. A
// mapping left in two pieces keeps its file in both, the second through a duplicate of its own.
void forgetSharedFileMappings(uintptr_t start, uintptr_t end) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return;
  }

  auto &state = sharedFileMappings.get();
  frg::vector<int, MemoryAllocator> closing{getAllocator()};
  {
    frg::unique_lock guard{state.lock};
    auto &mappings = state.mappings;
    for (size_t i = 0; i < mappings.size();) {
      auto mapping = mappings[i];
      if ((mapping.end <= start) || (mapping.start >= end)) {
        ++i;
        continue;
      }

      auto keepsHead = mapping.start < start;
      auto keepsTail = mapping.end > end;
      if (keepsHead) {
        mappings[i].end = start;
      } else if (keepsTail) {
        mappings[i].start = end;
      } else {
        closing.push(mapping.file);
        mappings[i] = mappings.back();
        mappings.pop();
        continue;
      }

      // A hole in the middle: the tail is a mapping of its own.
      int copy = -1;
      if (keepsHead && keepsTail && !files->duplicateHidden(mapping.file, &copy)) {
        mappings.push({end, mapping.end, copy});
      }
      ++i;
    }
  }

  for (auto file : closing) {
    files->close(file);
  }
}

} // namespace

static int mapFile(int fd, void *hint, size_t size, off_t offset,
                   desktop::MemoryPermissions permissions, int flags, void **window) {
  constexpr size_t kPageSize = 0x1000;

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  if (offset < 0 || (static_cast<uint64_t>(offset) % kPageSize)) {
    return EINVAL;
  }

  desktop::PagesetHandle pages;
  uint64_t at = 0;
  uint64_t extent = 0;
  if (auto error = files->pages(fd, &pages, &at, &extent)) {
    return error;
  }

  // Closed on every path. The table provided a duplicate so the mapping and descriptor can outlive
  // each other.
  desktop::base::Pageset owned(pages);

  auto rounded = (size + kPageSize - 1) & ~(kPageSize - 1);
  auto start = at + static_cast<uint64_t>(offset);

  desktop::VmarHandle vmar;
  if (auto error = desktop::base::processVmar(&vmar); failed(error)) {
    return errorOf(error);
  }

  desktop::VmarMapRequest request{};
  request.vmar = vmar;
  request.requestedStart = (flags & MAP_FIXED) ? reinterpret_cast<uintptr_t>(hint) : 0;
  request.size = rounded;

  // Private mappings are mapped read-only regardless of the request; the copy-on-write below makes
  // them writable. A private mapping of a writable window is refused, since a copy would stop
  // showing writes made through the original.
  //
  // Shared mappings get what was requested. A writable shared mapping writes the file directly,
  // since the pages are the cache; the file system is consulted at the first store to each page.
  auto isPrivate = (flags & MAP_PRIVATE) != 0;
  request.protection = (isPrivate ? desktop::MemoryPermissions::kRead : permissions);
  request.maximumProtection = request.protection;
  request.cache = desktop::MemoryCache::kWriteBack;
  request.pageset = pages;
  request.pagesetOffset = static_cast<size_t>(start);

  uintptr_t placed = 0;
  if (auto error = desktop::base::vmarMap(&request, &placed); failed(error)) {
    return errorOf(error);
  }

  // The copy is this process's memory, so like anonymous memory it may be given any protection
  // later; see anonymousRequest.
  if (isPrivate) {
    auto local = anonymousRequest(vmar, placed, rounded, permissions, 0);
    uintptr_t made = 0;
    if (auto error = desktop::base::vmarAlloc(&local, &made); failed(error)) {
      desktop::base::vmarFree(vmar, placed, rounded);
      return errorOf(error);
    }
  }

  // Stores through a writable shared mapping are stores to the file, which msync must be able to
  // flush; see Sysdeps<Msync>.
  auto writable = (permissions == desktop::MemoryPermissions::kReadWrite) ||
                  (permissions == desktop::MemoryPermissions::kReadWriteExecute);
  if (!isPrivate && writable) {
    int copy = -1;
    if (auto error = files->duplicateHidden(fd, &copy)) {
      desktop::base::vmarFree(vmar, placed, rounded);
      return error;
    }
    rememberSharedFileMapping(placed, placed + rounded, copy);
  }

  *window = reinterpret_cast<void *>(placed);
  return 0;
}

int Sysdeps<VmMap>::operator()(void *hint, size_t size, int prot, int flags, int fd, off_t offset,
                               void **window) {

  desktop::MemoryPermissions permissions;
  if (!permissionsOf(prot, permissions)) {
    return EINVAL;
  }

  // A file is a pageset, so mmap places its pages with vmarMap. MAP_PRIVATE additionally allocates
  // over the mapping, which is the copy-on-write vmarAlloc provides and the Loader uses for
  // writable segments.
  if (!(flags & MAP_ANONYMOUS) && (fd >= 0)) {
    return mapFile(fd, hint, size, offset, permissions, flags, window);
  }

  if (!(flags & MAP_ANONYMOUS)) {
    return ENOSYS;
  }

  auto requested = reinterpret_cast<uintptr_t>(hint);
  if ((flags & MAP_FIXED) && (!requested || (requested % 0x1000))) {
    return EINVAL;
  }

  desktop::VmarHandle vmar;
  if (auto error = desktop::base::processVmar(&vmar); failed(error)) {
    return errorOf(error);
  }

  // MAP_FIXED replaces whatever occupies the range, in one call, so the addresses are never free
  // for another thread's mmap to take. Protection was validated above, so an invalid value never
  // destroys the old range. A hint is only taken if nothing is there.
  auto options = (flags & MAP_FIXED) ? desktop::kVmarReplace : desktop::kVmarExclusive;
  auto request = anonymousRequest(vmar, requested, size, permissions, options);

  uintptr_t start = 0;
  auto result = desktop::base::vmarAlloc(&request, &start);

  // A fixed address outside the heap may be in a reservation the program lent the library.
  desktop::VmarHandle lent;
  if ((result == desktop::SystemCallError::kOutOfBounds) && (flags & MAP_FIXED) &&
      !failed(desktop::base::lentReservation(requested, size, &lent))) {
    request.vmar = lent;
    result = desktop::base::vmarAlloc(&request, &start);
  }

  // The hint is a preference unless MAP_FIXED makes it a requirement. It can only be honored within
  // this process's reservation and where nothing is mapped, so otherwise it is dropped rather than
  // failing.
  if (failed(result) && requested && !(flags & MAP_FIXED)) {
    request.requestedStart = 0;
    result = desktop::base::vmarAlloc(&request, &start);
  }

  // A fixed address no reservation of the library's holds is ENOMEM, as POSIX has it for addresses
  // outside the process's.
  if (result == desktop::SystemCallError::kOutOfBounds) {
    return ENOMEM;
  }
  if (failed(result)) {
    return errorOf(result);
  }

  // A file mapping the fixed range replaced is gone.
  if (flags & MAP_FIXED) {
    forgetSharedFileMappings(start, start + ((size + 0xfff) & ~uintptr_t{0xfff}));
  }

  *window = reinterpret_cast<void *>(start);
  return 0;
}

int Sysdeps<VmUnmap>::operator()(void *pointer, size_t size) {
  auto start = reinterpret_cast<uintptr_t>(pointer);
  auto result = desktop::base::release(start, size);

  // In a lent reservation, the pages are freed and the reservation stays its owner's.
  desktop::VmarHandle lent;
  if ((result == desktop::SystemCallError::kOutOfBounds) &&
      !failed(desktop::base::lentReservation(start, size, &lent))) {
    result = desktop::base::vmarFree(lent, start, size);
  }

  if (failed(result)) {
    return errorOf(result);
  }
  forgetSharedFileMappings(start, start + ((size + 0xfff) & ~uintptr_t{0xfff}));
  return 0;
}

// A store through a shared mapping is a store to the file's pages, which the file system writes
// back on its own about five seconds after the first, and whenever the file is flushed
// (services/files.md). So MS_SYNC flushes the file behind each writable shared mapping the range
// touches, as fsync does, which writes the whole file rather than only the range, and returns once
// that is done. MS_ASYNC has nothing to start, since the file system's timer will, and
// MS_INVALIDATE nothing to discard, since every mapping of a file shows its one set of pages.
// Private, anonymous and read-only mappings have nothing to write. A range with nothing mapped is
// not refused, as Linux refuses it with ENOMEM: only writable shared file mappings are recorded.
int Sysdeps<Msync>::operator()(void *pointer, size_t size, int flags) {
  if ((flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) ||
      ((flags & MS_ASYNC) && (flags & MS_SYNC))) {
    return EINVAL;
  }
  auto start = reinterpret_cast<uintptr_t>(pointer);
  if (start % 0x1000) {
    return EINVAL;
  }
  if (!(flags & MS_SYNC) || !size) {
    return 0;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  // Duplicates, so a file stays reachable while it is flushed even if another thread unmaps it
  // meanwhile, and the lock is not held across the flush.
  auto end = start + size;
  frg::vector<int, MemoryAllocator> flushing{getAllocator()};
  {
    auto &state = sharedFileMappings.get();
    frg::unique_lock guard{state.lock};
    for (const auto &mapping : state.mappings) {
      int copy = -1;
      if ((mapping.end > start) && (mapping.start < end) &&
          !files->duplicateHidden(mapping.file, &copy)) {
        flushing.push(copy);
      }
    }
  }

  int error = 0;
  for (auto file : flushing) {
    if (auto result = files->sync(file); result && !error) {
      error = result;
    }
    files->close(file);
  }
  return error;
}

namespace {
enum class Advice { kHint, kDiscard, kLazyFree };
} // namespace

// Advice is a hint, and only discarding has an effect: the rest are accepted and ignored, as they
// would be by a system with nothing to prefetch. MADV_DONTNEED discards at once, and MADV_FREE
// lazily frees (vmarLazyFree), so the pages go only when memory runs short and a write before then
// keeps them; as on Linux, it takes only private anonymous memory, and other mappings are EINVAL.
// A range with a hole is ENOMEM, as on Linux.
static int advise(void *pointer, size_t size, Advice advice) {
  if (reinterpret_cast<uintptr_t>(pointer) % 0x1000) {
    return EINVAL;
  }

  if ((advice == Advice::kHint) || !size) {
    return 0;
  }

  auto start = reinterpret_cast<uintptr_t>(pointer);
  auto lazy = (advice == Advice::kLazyFree);
  auto result = lazy ? desktop::base::lazyFree(start, size) : desktop::base::decommit(start, size);
  desktop::VmarHandle lent;
  if ((result == desktop::SystemCallError::kOutOfBounds) &&
      !failed(desktop::base::lentReservation(start, size, &lent))) {
    result = lazy ? desktop::base::vmarLazyFree(lent, start, size)
                  : desktop::base::vmarDecommit(lent, start, size);
  }
  if (result == desktop::SystemCallError::kNotFound) {
    return ENOMEM;
  }

  return failed(result) ? errorOf(result) : 0;
}

int Sysdeps<Madvise>::operator()(void *pointer, size_t size, int advice) {
  switch (advice) {
  case MADV_NORMAL:
  case MADV_RANDOM:
  case MADV_SEQUENTIAL:
  case MADV_WILLNEED:
    return advise(pointer, size, Advice::kHint);
  case MADV_DONTNEED:
    return advise(pointer, size, Advice::kDiscard);
  case MADV_FREE:
    return advise(pointer, size, Advice::kLazyFree);
  default:
    return EINVAL;
  }
}

// A memory file in the descriptor table; see services/files.md#memory-files. The name is checked as
// Linux checks it and then unused: nothing here lists a process's descriptors. MFD_CLOEXEC changes
// nothing, since no program image replaces another.
int Sysdeps<MemfdCreate>::operator()(const char *name, int flags, int *fd) {
  constexpr size_t kLongestName = 249;
  if (!name) {
    return EFAULT;
  }
  if ((strnlen(name, kLongestName + 1) > kLongestName) ||
      (static_cast<unsigned int>(flags) & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING))) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  return (files && files->makeMemoryFile)
             ? files->makeMemoryFile((flags & MFD_ALLOW_SEALING) != 0, fd)
             : ENOSYS;
}

// Never discards: POSIX advice may not change what memory holds, so POSIX_MADV_DONTNEED is only a
// hint here, as in glibc, unlike madvise's MADV_DONTNEED.
int Sysdeps<PosixMadvise>::operator()(void *pointer, size_t size, int advice) {
  switch (advice) {
  case POSIX_MADV_NORMAL:
  case POSIX_MADV_RANDOM:
  case POSIX_MADV_SEQUENTIAL:
  case POSIX_MADV_WILLNEED:
  case POSIX_MADV_DONTNEED:
    return advise(pointer, size, Advice::kHint);
  default:
    return EINVAL;
  }
}

int Sysdeps<VmProtect>::operator()(void *pointer, size_t size, int prot) {
  desktop::MemoryPermissions permissions;
  if (!permissionsOf(prot, permissions)) {
    return EINVAL;
  }

  // The heap, where mmap places everything, otherwise the program's own image, as a program
  // freezing its data after initialization expects, and otherwise a reservation the program lent
  // the library.
  auto start = reinterpret_cast<uintptr_t>(pointer);
  auto result = desktop::base::protect(start, size, permissions);
  if (result == desktop::SystemCallError::kOutOfBounds) {
    result = desktop::base::protectImage(start, size, permissions);
  }
  desktop::VmarHandle lent;
  if ((result == desktop::SystemCallError::kOutOfBounds) &&
      !failed(desktop::base::lentReservation(start, size, &lent))) {
    result = desktop::base::vmarProtect(lent, start, size, permissions);
  }

  // A range in neither, or with a hole, is ENOMEM, as POSIX has it for unmapped pages.
  if ((result == desktop::SystemCallError::kOutOfBounds) ||
      (result == desktop::SystemCallError::kNotFound)) {
    return ENOMEM;
  }

  return failed(result) ? errorOf(result) : 0;
}

namespace {
// Linux's coarse clocks, which trade precision for a cheaper read there, read the kernel clocks
// they stand for. So does its raw monotonic clock, which no time correction slews: the kernel's
// monotonic clock is never set or slewed at all. CLOCK_BOOTTIME is refused, since it would count
// time asleep, which the monotonic clock does not.
int fineClock(int clock) {
  switch (clock) {
  case CLOCK_REALTIME_COARSE:
    return CLOCK_REALTIME;
  case CLOCK_MONOTONIC_COARSE:
  case CLOCK_MONOTONIC_RAW:
    return CLOCK_MONOTONIC;
  default:
    return clock;
  }
}
} // namespace

// The two kernel clocks, and the processor time of this process and of the calling thread, which
// count microseconds.
int Sysdeps<ClockGet>::operator()(int clock, time_t *secs, long *nanos) {
  uint64_t nanoseconds = 0;

  clock = fineClock(clock);
  if ((clock == CLOCK_PROCESS_CPUTIME_ID) || (clock == CLOCK_THREAD_CPUTIME_ID)) {
    nanoseconds = processorMicroseconds(clock == CLOCK_THREAD_CPUTIME_ID) * 1000;
  } else if (auto result =
                 desktop::base::clockGet(static_cast<desktop::Clock>(clock), &nanoseconds);
             failed(result)) {
    return errorOf(result);
  }

  *secs = static_cast<time_t>(nanoseconds / 1000000000);
  *nanos = static_cast<long>(nanoseconds % 1000000000);
  return 0;
}

// Every clock advances a microsecond at a time (<base/system/time.h>), which asyncio and Python's
// time.get_clock_info ask about.
int Sysdeps<ClockGetres>::operator()(int clock, time_t *secs, long *nanos) {
  clock = fineClock(clock);
  if ((clock != CLOCK_REALTIME) && (clock != CLOCK_MONOTONIC) &&
      (clock != CLOCK_PROCESS_CPUTIME_ID) && (clock != CLOCK_THREAD_CPUTIME_ID)) {
    return EINVAL;
  }

  *secs = 0;
  *nanos = 1000;
  return 0;
}

// Only the real-time clock can be set, and only by a program whose manifest grants "clock".
int Sysdeps<ClockSet>::operator()(int clock, time_t secs, long nanos) {
  if (clock != CLOCK_REALTIME) {
    return EINVAL;
  }
  // Past the year 2554 does not fit the nanoseconds the clock is set in.
  if (secs < 0 || nanos < 0 || nanos >= 1000000000 ||
      static_cast<uint64_t>(secs) > (UINT64_MAX - static_cast<uint64_t>(nanos)) / 1000000000) {
    return EINVAL;
  }

  auto result = desktop::base::clockSet(desktop::base::systemHandle(),
                                        static_cast<uint64_t>(secs) * 1000000000 +
                                            static_cast<uint64_t>(nanos));
  if (result == SystemCallError::kAccessDenied || result == SystemCallError::kBadFile) {
    return EPERM;
  }
  return failed(result) ? errorOf(result) : 0;
}

// The creation mask umask() sets, which open(O_CREAT), mkdir() and their forms apply. A child
// starts with 022 rather than its parent's, as it starts with the default resource limits.
mode_t currentUmask = 022;

// The permission bits a creation asks for, less the creation mask.
uint16_t createdMode(mode_t mode) { return static_cast<uint16_t>(mode & 07777 & ~currentUmask); }

int Sysdeps<Umask>::operator()(mode_t mode, mode_t *old) {
  *old = currentUmask;
  currentUmask = mode & 0777;
  return 0;
}

// Sleeps on a port of its own until a deadline on the monotonic clock, since a sleep is a duration
// and should not change if the date is set. A caught attention event ends it with EINTR and what is
// left of it once its handler has run, whatever its SA_RESTART, as POSIX has nanosleep.
int Sysdeps<Sleep>::operator()(time_t *secs, long *nanos) {
  if (*secs < 0 || *nanos < 0 || *nanos >= 1000000000l) {
    return EINVAL;
  }
  if (!*secs && !*nanos) {
    return 0;
  }

  uint64_t deadline = 0;
  if (auto error = deadlineAfter(
          nanosecondsOf(static_cast<uint64_t>(*secs), static_cast<uint64_t>(*nanos)), &deadline)) {
    return error;
  }

  auto error = desktop::base::interruptible(false, [deadline] {
    desktop::PortHandle port;
    if (failed(desktop::base::portCreate(&port))) {
      return ENOMEM;
    }

    desktop::PortPacket packet{};
    auto waited = SystemCallError::kSuccess;
    {
      desktop::base::AttentionWatch attention(port);
      size_t count = 1;
      waited = desktop::base::portWait(port, &packet, &count, deadline);
    }
    desktop::PortPacket rest[4];
    size_t taken = 4;
    while ((desktop::base::portWait(port, rest, &taken, 0) == SystemCallError::kSuccess) && taken) {
      taken = 4;
    }
    (void)desktop::base::handleClose(port);

    if (waited == SystemCallError::kTimedOut) {
      return 0;
    }
    return failed(waited) ? errorOf(waited) : EINTR;
  });

  if (error == EINTR) {
    uint64_t now = 0;
    (void)desktop::base::clockGet(desktop::Clock::kMonotonic, &now);
    auto left = (deadline > now) ? deadline - now : 0;
    *secs = static_cast<time_t>(left / 1000000000);
    *nanos = static_cast<long>(left % 1000000000);
  }
  return error;
}

// Everything below goes through the <base/files.h> table, which the file library installs before
// the program's code runs.
//
// A table rather than direct calls because reaching a file system needs a Cap'n Proto client and
// executor, linked above this library; a program without a file library gets ENOSYS. Write is not
// among these, since the terminal is not reached through a descriptor table here.
int Sysdeps<Open>::operator()(const char *pathname, int flags, mode_t mode, int *fd) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->open(pathname, flags, createdMode(mode), fd) : ENOSYS;
}

// openat(), used by tree walkers to open what they descend into (toybox's lib/dirtree.c in
// particular).
int Sysdeps<Openat>::operator()(int dirfd, const char *path, int flags, mode_t mode, int *fd) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->openAt(dirfd, path, flags, createdMode(mode), fd) : ENOSYS;
}

int Sysdeps<OpenDir>::operator()(const char *path, int *handle) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->openDirectory(path, handle) : ENOSYS;
}

int Sysdeps<ReadEntries>::operator()(int handle, void *buffer, size_t maxSize, size_t *bytesRead) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->readEntries(handle, buffer, maxSize, bytesRead) : ENOSYS;
}

int Sysdeps<Read>::operator()(int fd, void *buffer, size_t count, ssize_t *transferred) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  // Blocking reads of pipes, terminals and sockets are where caught attention events are taken;
  // see <base/signal.h>.
  long moved = 0;
  auto error =
      desktop::base::interruptible(true, [&] { return files->read(fd, buffer, count, &moved); });
  if (!error) {
    *transferred = static_cast<ssize_t>(moved);
  }

  return error;
}

int Sysdeps<Pread>::operator()(int fd, void *buffer, size_t count, off_t offset,
                               ssize_t *transferred) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  long moved = 0;
  auto error = files->readAt(fd, buffer, count, offset, &moved);
  if (!error) {
    *transferred = static_cast<ssize_t>(moved);
  }
  return error;
}

int Sysdeps<Pwrite>::operator()(int fd, const void *buffer, size_t count, off_t offset,
                                ssize_t *transferred) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  long moved = 0;
  auto error = files->writeAt(fd, buffer, count, offset, &moved);
  if (!error) {
    *transferred = static_cast<ssize_t>(moved);
  }
  return error;
}

int Sysdeps<Readv>::operator()(int fd, const struct iovec *vectors, int count,
                               ssize_t *transferred) {
  if (count < 0) {
    return EINVAL;
  }

  size_t total = 0;
  for (int index = 0; index < count; ++index) {
    if (vectors[index].iov_len > static_cast<size_t>(SSIZE_MAX) - total) {
      return EINVAL;
    }
    total += vectors[index].iov_len;
  }

  *transferred = 0;
  for (int index = 0; index < count; ++index) {
    ssize_t moved = 0;
    if (auto error = sysdep<Read>(fd, vectors[index].iov_base, vectors[index].iov_len, &moved)) {
      // As with writev(), report a partial transfer rather than an error that follows it.
      return *transferred ? 0 : error;
    }

    *transferred += moved;
    if (static_cast<size_t>(moved) < vectors[index].iov_len) {
      break;
    }
  }

  return 0;
}

// Waits for the kernel's generator to be seeded, as getrandom does on Linux. See kernel/random.md.
int Sysdeps<GetEntropy>::operator()(void *buffer, size_t length) {
  switch (desktop::base::randomRead(buffer, length, desktop::kDeadlineNever)) {
  case desktop::SystemCallError::kSuccess:
    return 0;
  case desktop::SystemCallError::kFault:
    return EFAULT;
  case desktop::SystemCallError::kInterrupted:
    return EINTR;
  default:
    return EIO;
  }
}

int Sysdeps<Close>::operator()(int fd) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->close(fd) : ENOSYS;
}

int Sysdeps<Seek>::operator()(int fd, off_t offset, int whence, off_t *position) {
  const auto *files = desktop::base::fileOperations();

  // ESPIPE rather than ENOSYS without a file library: only the terminal is open and it is not
  // seekable, and mlibc's stdio asks every stream this to choose buffering.
  if (!files) {
    return ESPIPE;
  }

  int64_t reached = 0;
  auto error = files->seek(fd, offset, whence, &reached);
  if (!error) {
    *position = static_cast<off_t>(reached);
  }

  return error;
}

int Sysdeps<Stat>::operator()(mlibc::fsfd_target fsfdt, int fd, const char *path, int flags,
                              struct stat *statbuf) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  // Three of the four target forms: `path` alone, `fd` alone, and `fd_path` (a path relative to a
  // descriptor: fstatat(), called once per entry in a directory walk). `none` names nothing.
  desktop::base::FileInformation information;
  int error = ENOSYS;
  auto follow = !(flags & AT_SYMLINK_NOFOLLOW);

  switch (fsfdt) {
  case mlibc::fsfd_target::path:
    error = files->measure(-1, path, follow, &information);
    break;

  case mlibc::fsfd_target::fd:
    error = files->measure(fd, nullptr, true, &information);
    break;

  case mlibc::fsfd_target::fd_path:
    error = files->measureAt(fd, path, follow, &information);
    break;

  default:
    return ENOSYS;
  }

  if (error) {
    return error;
  }

  // Every file belongs to the one user, so no format stores an owner.
  *statbuf = {};
  statbuf->st_dev = static_cast<dev_t>(information.device);
  statbuf->st_uid = kUser;
  statbuf->st_gid = kGroup;

  // The mode a file system reported, as it stores it, whatever the mount or view allows: access()
  // says whether a write would succeed, and a copy taken from a read-only volume keeps the mode the
  // file had. What no file system describes has the mode Linux gives it: a terminal its owner reads
  // and writes and others may write to, a pipe, a counter or memory its owner reads and writes, and
  // a socket's descriptor anyone may use. See services/files.md#permissions.
  mode_t type = S_IFREG;
  mode_t undescribed = 0600;
  switch (information.kind) {
  case desktop::base::FileKind::kDirectory:
    type = S_IFDIR;
    undescribed = 0755;
    break;

  case desktop::base::FileKind::kCharacter:
  case desktop::base::FileKind::kDevice:
    type = S_IFCHR;
    undescribed = 0620;
    break;

  case desktop::base::FileKind::kRegular:
    break;

  case desktop::base::FileKind::kSymbolic:
    type = S_IFLNK;
    undescribed = 0777;
    break;

  // A stream that is not a terminal: a pipe, or an end held elsewhere. S_IFIFO rather than S_IFCHR,
  // so isatty() says no.
  case desktop::base::FileKind::kFifo:
    type = S_IFIFO;
    break;

  case desktop::base::FileKind::kSocket:
    type = S_IFSOCK;
    undescribed = 0777;
    break;
  }
  statbuf->st_mode = type | (information.described ? (information.mode & 07777) : undescribed);

  // One time for all three fields. FAT records the write time, plus a last-read date without a time
  // of day and a creation time, neither of which is what st_mtim callers want, so the write time is
  // used for all three rather than inventing two. A format recording none leaves them zero, meaning
  // unknown (ls prints the epoch either way).
  auto seconds = static_cast<time_t>(information.modified);
  statbuf->st_mtim = {seconds, 0};
  statbuf->st_atim = {seconds, 0};
  statbuf->st_ctim = {seconds, 0};

  // The inode number, which identifies two names as the same file. Zero from formats without
  // numbering would make any two such files compare equal; zsh finds its working directory by
  // comparing stat(".") with stat($HOME).
  statbuf->st_ino = static_cast<ino_t>(information.inode);

  statbuf->st_size = static_cast<off_t>(information.size);
  statbuf->st_nlink = 1;
  statbuf->st_blksize = 0x1000;
  statbuf->st_blocks = static_cast<blkcnt_t>((information.allocated + 511) / 512);
  return 0;
}

// Space on the volume holding a name, as df reads it.
//
// mlibc returns ENOSYS without these. The file library answers, since only the mount table knows
// which volume a path is on, which needs an RPC client (see FileOperations).
//
// f_bavail equals f_bfree since there is no reserved space. f_ffree is zero rather than invented:
// no format here has a fixed number of objects.
static int fillStatvfs(const desktop::base::FileSpace &from, struct statvfs *out) {
  *out = {};
  out->f_bsize = from.blockSize;
  out->f_frsize = from.blockSize;
  out->f_blocks = from.totalBlocks;
  out->f_bfree = from.freeBlocks;
  out->f_bavail = from.freeBlocks;
  out->f_files = from.files;
  out->f_namemax = 255;
  return 0;
}

int Sysdeps<Statvfs>::operator()(const char *path, struct statvfs *out) {
  const auto *files = desktop::base::fileOperations();
  if (!files || !files->space) {
    return ENOSYS;
  }

  desktop::base::FileSpace space;
  if (auto error = files->space(-1, path, &space)) {
    return error;
  }

  return fillStatvfs(space, out);
}

int Sysdeps<Fstatvfs>::operator()(int fd, struct statvfs *out) {
  const auto *files = desktop::base::fileOperations();
  if (!files || !files->space) {
    return ENOSYS;
  }

  desktop::base::FileSpace space;
  if (auto error = files->space(fd, nullptr, &space)) {
    return error;
  }

  return fillStatvfs(space, out);
}

int Sysdeps<Readlink>::operator()(const char *path, void *buffer, size_t capacity,
                                  ssize_t *length) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  size_t used = 0;
  auto error = files->readLink(AT_FDCWD, path, buffer, capacity, &used);
  if (!error) {
    *length = static_cast<ssize_t>(used);
  }
  return error;
}

int Sysdeps<Readlinkat>::operator()(int directory, const char *path, void *buffer, size_t capacity,
                                    ssize_t *length) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  size_t used = 0;
  auto error = files->readLink(directory, path, buffer, capacity, &used);
  if (!error) {
    *length = static_cast<ssize_t>(used);
  }
  return error;
}

int Sysdeps<Symlink>::operator()(const char *target, const char *path) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->makeLink(target, AT_FDCWD, path) : ENOSYS;
}

int Sysdeps<Symlinkat>::operator()(const char *target, int directory, const char *path) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->makeLink(target, directory, path) : ENOSYS;
}

// No file system has hard links, so link() is refused as Linux refuses it on a file system without
// them. Programs that make one, such as OpenSSH backing up known_hosts, report the error and go on.
int Sysdeps<Link>::operator()(const char *old_path, const char *new_path) {
  (void)old_path;
  (void)new_path;
  return EPERM;
}

int Sysdeps<Linkat>::operator()(int olddirfd, const char *old_path, int newdirfd,
                                const char *new_path, int flags) {
  (void)olddirfd;
  (void)old_path;
  (void)newdirfd;
  (void)new_path;
  return (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_FOLLOW)) ? EINVAL : EPERM;
}

int Sysdeps<Access>::operator()(const char *path, int mode) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->access(AT_FDCWD, path, mode) : ENOSYS;
}

// Modifications, all through the same table. See services/files.md.
int Sysdeps<Ftruncate>::operator()(int fd, size_t size) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->resize(fd, nullptr, size) : ENOSYS;
}

// posix_fallocate() passes its off_t length on as a size_t, so a negative one arrives huge.
int Sysdeps<Fallocate>::operator()(int fd, off_t offset, size_t size) {
  if ((offset < 0) || !size || (size > static_cast<size_t>(INT64_MAX))) {
    return EINVAL;
  }
  const auto *files = desktop::base::fileOperations();
  return (files && files->allocate)
             ? files->allocate(fd, static_cast<uint64_t>(offset), static_cast<uint64_t>(size))
             : ENOSYS;
}

int Sysdeps<Truncate>::operator()(const char *path, off_t length) {
  if (length < 0) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  return files ? files->resize(-1, path, static_cast<uint64_t>(length)) : ENOSYS;
}

// unlink() and unlinkat(): the flag says which kind the name is expected to be; rmdir() also
// arrives here as well as through Rmdir.
int Sysdeps<Unlinkat>::operator()(int dirfd, const char *path, int flags) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  if (flags & ~AT_REMOVEDIR) {
    return EINVAL;
  }

  return files->remove(dirfd, path, (flags & AT_REMOVEDIR) != 0);
}

int Sysdeps<Rmdir>::operator()(const char *path) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->remove(AT_FDCWD, path, true) : ENOSYS;
}

int Sysdeps<Mkdir>::operator()(const char *path, mode_t mode) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->makeDirectory(AT_FDCWD, path, createdMode(mode)) : ENOSYS;
}

int Sysdeps<Mkdirat>::operator()(int dirfd, const char *path, mode_t mode) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->makeDirectory(dirfd, path, createdMode(mode)) : ENOSYS;
}

int Sysdeps<Rename>::operator()(const char *path, const char *newPath) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->rename(AT_FDCWD, path, AT_FDCWD, newPath) : ENOSYS;
}

int Sysdeps<Renameat>::operator()(int olddirfd, const char *path, int newdirfd,
                                  const char *newPath) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->rename(olddirfd, path, newdirfd, newPath) : ENOSYS;
}

int Sysdeps<Fsync>::operator()(int fd) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->sync(fd) : ENOSYS;
}

// Every volume. sync() has no way to report a failure, so none is.
void Sysdeps<Sync>::operator()() {
  if (const auto *files = desktop::base::fileOperations()) {
    (void)files->syncAll();
  }
}

// The same request as fsync: File.flush writes a file's pages and its length together, and there
// is no other metadata for fsync to add.
int Sysdeps<Fdatasync>::operator()(int fd) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->sync(fd) : ENOSYS;
}

// The file system keeps what it can of the mode: all of it on a volume and in /tmp, only the
// owner's write bit on FAT (services/files.md#permissions).
int Sysdeps<Chmod>::operator()(const char *path, mode_t mode) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->setMode(AT_FDCWD, path, true, static_cast<uint16_t>(mode & 07777)) : ENOSYS;
}

int Sysdeps<Fchmod>::operator()(int fd, mode_t mode) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->setMode(fd, nullptr, true, static_cast<uint16_t>(mode & 07777)) : ENOSYS;
}

int Sysdeps<Fchmodat>::operator()(int fd, const char *path, mode_t mode, int flags) {
  if (flags & ~AT_SYMLINK_NOFOLLOW) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  return files ? files->setMode(fd, path, !(flags & AT_SYMLINK_NOFOLLOW),
                                static_cast<uint16_t>(mode & 07777))
               : ENOSYS;
}

// Every file already belongs to the one user and its group, so giving it to them, or leaving either
// as it is with -1, changes nothing and succeeds once the target is found. Any other owner is
// EPERM, as for a user who is not root, which is how cp, tar and rsync expect a refusal to look.
int Sysdeps<Fchownat>::operator()(int fd, const char *path, uid_t owner, gid_t group, int flags) {
  if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  desktop::base::FileInformation information;
  int error = 0;
  if (path && *path) {
    error = files->measureAt(fd, path, !(flags & AT_SYMLINK_NOFOLLOW), &information);
  } else if (!(flags & AT_EMPTY_PATH)) {
    error = ENOENT;
  } else {
    error = files->measure(fd, nullptr, true, &information);
  }
  if (error) {
    return error;
  }

  auto ownerKept = (owner == static_cast<uid_t>(-1)) || (owner == kUser);
  auto groupKept = (group == static_cast<gid_t>(-1)) || (group == kGroup);
  return (ownerKept && groupKept) ? 0 : EPERM;
}

// The flags change nothing here: there is one user, so AT_EACCESS asks what access() does, and a
// link is followed either way.
int Sysdeps<Faccessat>::operator()(int dirfd, const char *path, int mode, int flags) {
  (void)flags;

  const auto *files = desktop::base::fileOperations();
  return files ? files->access(dirfd, path, mode) : ENOSYS;
}

int Sysdeps<Utimensat>::operator()(int dirfd, const char *path, const struct timespec times[2],
                                   int flags) {
  if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) {
    return EINVAL;
  }
  if (path && !*path && !(flags & AT_EMPTY_PATH)) {
    return ENOENT;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  // Both values are validated though access time is not stored. UTIME_NOW and UTIME_OMIT are
  // tv_nsec values; tv_sec is ignored for either.
  if (times) {
    for (unsigned index = 0; index < 2; ++index) {
      auto nanoseconds = times[index].tv_nsec;
      if ((nanoseconds != UTIME_NOW) && (nanoseconds != UTIME_OMIT) &&
          ((nanoseconds < 0) || (nanoseconds >= 1000000000))) {
        return EINVAL;
      }
    }
  }

  auto updateModified = !times || (times[1].tv_nsec != UTIME_OMIT);
  uint64_t modified = 0;
  if (updateModified) {
    auto now = !times || (times[1].tv_nsec == UTIME_NOW);
    if (now) {
      time_t seconds = 0;
      long nanoseconds = 0;
      if (auto error = sysdep<ClockGet>(CLOCK_REALTIME, &seconds, &nanoseconds)) {
        return error;
      }
      if (seconds < 0) {
        return EINVAL;
      }
      modified = static_cast<uint64_t>(seconds);
    } else {
      if (times[1].tv_sec < 0) {
        return EINVAL;
      }
      modified = static_cast<uint64_t>(times[1].tv_sec);
    }
  }

  auto descriptorTarget = !path || !*path;
  return files->setTimes(dirfd, descriptorTarget ? nullptr : path, !(flags & AT_SYMLINK_NOFOLLOW),
                         updateModified, modified);
}

int Sysdeps<GetCwd>::operator()(char *buffer, size_t size) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->getCwd(buffer, size) : ENOSYS;
}

int Sysdeps<Chdir>::operator()(const char *path) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->chdir(path) : ENOSYS;
}

int Sysdeps<Fchdir>::operator()(int fd) {
  const auto *files = desktop::base::fileOperations();
  return (files && files->fchdir) ? files->fchdir(fd) : ENOSYS;
}

int Sysdeps<Dup>::operator()(int fd, int flags, int *newFd) {
  if (flags & ~O_CLOEXEC) {
    return EINVAL;
  }
  const auto *files = desktop::base::fileOperations();
  return files ? files->duplicate(fd, 0, newFd) : ENOSYS;
}

int Sysdeps<Dup2>::operator()(int fd, int flags, int newFd) {
  if (flags & ~O_CLOEXEC) {
    return EINVAL;
  }
  const auto *files = desktop::base::fileOperations();
  return files ? files->duplicateTo(fd, newFd) : ENOSYS;
}

int Sysdeps<Flock>::operator()(int fd, int options) {
  const auto *files = desktop::base::fileOperations();
  return (files && files->lockDescription) ? files->lockDescription(fd, options) : ENOSYS;
}

int Sysdeps<Fcntl>::operator()(int fd, int request, va_list args, int *result) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  switch (request) {
  case F_DUPFD:
  case F_DUPFD_CLOEXEC:
    return files->duplicate(fd, va_arg(args, int), result);
  // FD_CLOEXEC is neither kept nor reported, since no program image replaces another, but the
  // descriptor must be open.
  case F_GETFD:
  case F_SETFD: {
    int flags = 0;
    *result = 0;
    return files->statusFlags(fd, &flags);
  }
  case F_GETFL:
    return files->statusFlags(fd, result);
  case F_SETFL: {
    // Only O_NONBLOCK changes anything; see FileOperations::setStatusFlags.
    auto flags = va_arg(args, int);
    *result = 0;
    return files->setStatusFlags ? files->setStatusFlags(fd, flags) : 0;
  }
  case F_GETLK:
    *result = 0;
    return files->testLock ? files->testLock(fd, va_arg(args, struct flock *)) : ENOSYS;
  case F_SETLK:
  case F_SETLKW:
    *result = 0;
    return files->lock ? files->lock(fd, va_arg(args, struct flock *), request == F_SETLKW)
                       : ENOSYS;
  // A memory file's seals; EINVAL for any other descriptor.
  case F_ADD_SEALS:
  case F_GET_SEALS: {
    auto adding = (request == F_ADD_SEALS) ? va_arg(args, int) : 0;
    int seals = 0;
    if (auto error = files->seal ? files->seal(fd, adding, &seals) : EINVAL) {
      return error;
    }
    *result = (request == F_GET_SEALS) ? seals : 0;
    return 0;
  }
  default:
    return EINVAL;
  }
}

int Sysdeps<Tcgetattr>::operator()(int fd, struct termios *attr) {
  if (sysdep<Isatty>(fd)) {
    return ENOTTY;
  }

  // The flags the terminal implements, read from the terminal. Everything else is fixed, so a
  // program that reads the mode, changes one of them and writes it back gets exactly that change.
  // See services/terminal.md.
  desktop::base::TerminalSettings mode;
  const auto *files = desktop::base::fileOperations();
  if (files && files->terminalMode) {
    if (auto error = files->terminalMode(fd, &mode)) {
      return error;
    }
  }

  *attr = {};
  attr->c_iflag = mode.translateReturn ? ICRNL : 0;
  attr->c_oflag = (mode.processOutput ? OPOST : 0) | (mode.translateNewline ? ONLCR : 0);
  attr->c_cflag = B38400 | CS8 | CREAD;
  attr->c_lflag =
      (mode.canonical ? ICANON : 0) | (mode.echo ? ECHO : 0) | (mode.signals ? ISIG : 0);
  attr->c_cc[VINTR] = 3;
  attr->c_cc[VQUIT] = 28;
  attr->c_cc[VSUSP] = 26;
  attr->c_cc[VERASE] = 127;
  attr->c_cc[VKILL] = 21;
  attr->c_cc[VEOF] = 4;
  attr->c_cc[VMIN] = mode.minimum;
  return 0;
}

int Sysdeps<Tcsetattr>::operator()(int fd, int, const struct termios *attr) {
  if (sysdep<Isatty>(fd)) {
    return ENOTTY;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files || !files->setTerminalMode) {
    // Succeeds: a program without a file table has no terminal to change.
    return 0;
  }

  desktop::base::TerminalSettings mode;
  mode.canonical = (attr->c_lflag & ICANON) != 0;
  mode.echo = (attr->c_lflag & ECHO) != 0;
  mode.signals = (attr->c_lflag & ISIG) != 0;
  mode.translateReturn = (attr->c_iflag & ICRNL) != 0;
  mode.processOutput = (attr->c_oflag & OPOST) != 0;
  mode.translateNewline = (attr->c_oflag & ONLCR) != 0;
  mode.minimum = attr->c_cc[VMIN];
  return files->setTerminalMode(fd, &mode);
}

// A write to a terminal returns once its bytes are in the pseudoterminal's output ring, where the
// master reads them; nothing here holds them on the way, so there is nothing to wait for. getpass()
// calls this.
int Sysdeps<Tcdrain>::operator()(int fd) {
  if (sysdep<Isatty>(fd)) {
    return ENOTTY;
  }
  return 0;
}

// posix_openpt(), ptsname() and unlockpt() over the descriptor table's pseudoterminals; see
// FileOperations::openTerminal. A slave end is never locked, and grantpt() has no owners to change.
int Sysdeps<Openpt>::operator()(int flags, int *fd) {
  const auto *files = desktop::base::fileOperations();
  return (files && files->openTerminal) ? files->openTerminal(flags, fd) : ENOSYS;
}

int Sysdeps<Ptsname>::operator()(int fd, char *buffer, size_t length) {
  const auto *files = desktop::base::fileOperations();
  return (files && files->terminalName) ? files->terminalName(fd, buffer, length) : ENOTTY;
}

int Sysdeps<Unlockpt>::operator()(int fd) {
  char name[64];
  return sysdep<Ptsname>(fd, name, sizeof(name));
}

int Sysdeps<Ttyname>::operator()(int fd, char *buffer, size_t size) {
  if (sysdep<Isatty>(fd)) {
    return ENOTTY;
  }
  constexpr char name[] = "/dev/console";
  if (size < sizeof(name)) {
    return ERANGE;
  }
  memcpy(buffer, name, sizeof(name));
  return 0;
}

int Sysdeps<Tcgetwinsize>::operator()(int fd, struct winsize *window) {
  if (sysdep<Isatty>(fd)) {
    return ENOTTY;
  }

  *window = {};
  uint16_t columns = 0;
  uint16_t rows = 0;
  const auto *files = desktop::base::fileOperations();
  if (files && files->windowSize && !files->windowSize(fd, &columns, &rows) && columns && rows) {
    window->ws_col = columns;
    window->ws_row = rows;
    return 0;
  }

  // A stream that claims to be a terminal but has no screen, such as a test capture. Report some
  // width, since a line editor dividing by zero is worse than one drawing at the wrong width.
  window->ws_col = 80;
  window->ws_row = 25;
  return 0;
}

int Sysdeps<Ioctl>::operator()(int fd, unsigned long request, void *argument, int *result) {
  if (request == TIOCGPGRP) {
    *static_cast<pid_t *>(argument) = sysdep<GetPid>();
    *result = 0;
    return 0;
  }
  // There are no process groups. On a pseudoterminal's master end, the foreground is the process
  // its interrupts, window changes and hang-up are posted to; anywhere else, as when a shell gives
  // its terminal to a job, it is accepted and changes nothing.
  if (request == TIOCSPGRP) {
    const auto *files = desktop::base::fileOperations();
    const auto *spawn = desktop::base::spawnOperations();
    if (files && files->setTerminalSession && spawn && spawn->child) {
      // A process ID names nothing to post to by itself: only this process and the children it
      // started are reachable, through handles it holds.
      auto id = *static_cast<const pid_t *>(argument);
      desktop::ProcessHandle child;
      auto self = id == sysdep<GetPid>();
      if (!self) {
        (void)spawn->child(static_cast<uint64_t>(id), &child);
      }
      auto error = files->setTerminalSession(fd, self ? desktop::kCurrentProcess : child);
      if (child.isValid()) {
        (void)desktop::base::handleClose(child);
      }
      if (error && (error != ENOTTY)) {
        return error;
      }
    }
    *result = 0;
    return 0;
  }
  // A terminal's mode, as Linux programs read and set it, which tcgetattr and tcsetattr serve.
  if (request == TCGETS) {
    auto error = sysdep<Tcgetattr>(fd, static_cast<struct termios *>(argument));
    if (!error) {
      *result = 0;
    }
    return error;
  }
  if ((request == TCSETS) || (request == TCSETSW) || (request == TCSETSF)) {
    const int when = (request == TCSETS) ? TCSANOW : ((request == TCSETSW) ? TCSADRAIN : TCSAFLUSH);
    auto error = sysdep<Tcsetattr>(fd, when, static_cast<const struct termios *>(argument));
    if (!error) {
      *result = 0;
    }
    return error;
  }
  if (request == TIOCGWINSZ) {
    auto error = sysdep<Tcgetwinsize>(fd, static_cast<struct winsize *>(argument));
    if (!error) {
      *result = 0;
    }
    return error;
  }

  const auto *files = desktop::base::fileOperations();
  if (request == TIOCSWINSZ) {
    if (!files || !files->setWindowSize) {
      return ENOTTY;
    }
    const auto *window = static_cast<const struct winsize *>(argument);
    auto error = files->setWindowSize(fd, window->ws_col, window->ws_row);
    if (!error) {
      *result = 0;
    }
    return error;
  }
  // There are no sessions, so a terminal is controlling for whoever holds it.
  if ((request == TIOCSCTTY) || (request == TIOCNOTTY)) {
    if (sysdep<Isatty>(fd)) {
      return ENOTTY;
    }
    *result = 0;
    return 0;
  }
  if (request == FIONREAD) {
    if (!files || !files->readableBytes) {
      return ENOTTY;
    }
    auto error = files->readableBytes(fd, static_cast<int *>(argument));
    if (!error) {
      *result = 0;
    }
    return error;
  }
  if (request == FIONBIO) {
    int flags = 0;
    if (!files || !files->statusFlags || !files->setStatusFlags) {
      return ENOTTY;
    }
    if (auto error = files->statusFlags(fd, &flags)) {
      return error;
    }
    flags = *static_cast<int *>(argument) ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    auto error = files->setStatusFlags(fd, flags);
    if (!error) {
      *result = 0;
    }
    return error;
  }
  return ENOTTY;
}

// Sockets: each goes to the descriptor table's socket entry of the same name, which speaks to the
// network service for a network socket (see services/network.md#sockets) and to the peer's channel
// for a local one (see services/local-sockets.md).
namespace {
const desktop::base::FileOperations *socketOperations() {
  const auto *files = desktop::base::fileOperations();
  return (files && files->socket) ? files : nullptr;
}
} // namespace

int Sysdeps<Socket>::operator()(int family, int type, int protocol, int *fd) {
  const auto *files = socketOperations();
  return files ? files->socket(family, type, protocol, fd) : EAFNOSUPPORT;
}

int Sysdeps<Socketpair>::operator()(int domain, int type, int protocol, int *fds) {
  const auto *files = socketOperations();
  return files ? files->socketPair(domain, type, protocol, fds) : EAFNOSUPPORT;
}

int Sysdeps<Bind>::operator()(int fd, const struct sockaddr *address, socklen_t length) {
  const auto *files = socketOperations();
  return files ? files->bind(fd, address, length) : ENOTSOCK;
}

int Sysdeps<Connect>::operator()(int fd, const struct sockaddr *address, socklen_t length) {
  const auto *files = socketOperations();
  // Not resumed after a handler, as POSIX has it: the connection goes on being made, and a second
  // connect would find it under way.
  return files ? desktop::base::interruptible(false,
                                              [&] { return files->connect(fd, address, length); })
               : ENOTSOCK;
}

int Sysdeps<Listen>::operator()(int fd, int backlog) {
  const auto *files = socketOperations();
  return files ? files->listen(fd, backlog) : ENOTSOCK;
}

int Sysdeps<Accept>::operator()(int fd, int *newFd, struct sockaddr *address, socklen_t *length,
                                int flags) {
  const auto *files = socketOperations();
  return files ? desktop::base::interruptible(
                     true, [&] { return files->accept(fd, flags, address, length, newFd); })
               : ENOTSOCK;
}

int Sysdeps<MsgSend>::operator()(int fd, const struct msghdr *message, int flags, ssize_t *length) {
  const auto *files = socketOperations();
  return files ? desktop::base::interruptible(
                     true, [&] { return files->sendMessage(fd, message, flags, length); })
               : ENOTSOCK;
}

int Sysdeps<MsgRecv>::operator()(int fd, struct msghdr *message, int flags, ssize_t *length) {
  const auto *files = socketOperations();
  return files ? desktop::base::interruptible(
                     true, [&] { return files->receiveMessage(fd, message, flags, length); })
               : ENOTSOCK;
}

int Sysdeps<GetSockopt>::operator()(int fd, int layer, int number, void *buffer, socklen_t *size) {
  const auto *files = socketOperations();
  return files ? files->getSocketOption(fd, layer, number, buffer, size) : ENOTSOCK;
}

int Sysdeps<SetSockopt>::operator()(int fd, int layer, int number, const void *buffer,
                                    socklen_t size) {
  const auto *files = socketOperations();
  return files ? files->setSocketOption(fd, layer, number, buffer, size) : ENOTSOCK;
}

int Sysdeps<Shutdown>::operator()(int fd, int how) {
  const auto *files = socketOperations();
  return files ? files->shutdown(fd, how) : ENOTSOCK;
}

int Sysdeps<Sockname>::operator()(int fd, struct sockaddr *address, socklen_t capacity,
                                  socklen_t *length) {
  const auto *files = socketOperations();
  return files ? files->socketName(fd, false, address, capacity, length) : ENOTSOCK;
}

int Sysdeps<Peername>::operator()(int fd, struct sockaddr *address, socklen_t capacity,
                                  socklen_t *length) {
  const auto *files = socketOperations();
  return files ? files->socketName(fd, true, address, capacity, length) : ENOTSOCK;
}

// Which families getaddrinfo()'s AI_ADDRCONFIG keeps, the default when a program passes no hints.
// A machine with an address of neither family, such as one with no network attached, reports both,
// so the lookup is not narrowed at all, as glibc does: mlibc would otherwise refuse every name with
// EAI_NONAME before the resolver is asked, localhost among them.
int Sysdeps<InetConfigured>::operator()(bool *ipv4, bool *ipv6) {
  *ipv4 = false;
  *ipv6 = false;
  const auto *files = desktop::base::fileOperations();
  if (files && files->addressesConfigured) {
    if (int error = files->addressesConfigured(ipv4, ipv6)) {
      return error;
    }
  }

  if (!*ipv4 && !*ipv6) {
    *ipv4 = true;
    *ipv6 = true;
  }
  return 0;
}

namespace {

// Signals something other than the program itself delivers: the attention signals, the faults
// exceptions stand for, SIGPIPE from a write to a pipe nobody reads (files.cpp) and SIGABRT from
// abort(). A handler for any other runs only when the program raises it. SIGCANCEL is mlibc's own,
// installed for pthread_cancel, so its handler says nothing about the program.
bool deliveredHere(int signal) {
  return desktop::base::attentionEventOf(signal) || desktop::base::synchronousSignal(signal) ||
         (signal == SIGPIPE) || (signal == SIGABRT) || (signal == SIGCANCEL);
}

// One bit per signal number, set once the note about its handler has been logged.
std::atomic<uint64_t> UndeliveredWarned[2] = {};

// A debug line rather than a warning: programs commonly install one cleanup handler for every
// signal that would end them (toybox, LLVM), which is right and expects nothing. A program waiting
// for one is refused instead; see Sigtimedwait.
void noteUndelivered(int signal) {
  if ((signal <= 0) || (signal >= 128)) {
    return;
  }
  auto bit = uint64_t{1} << (signal % 64);
  if (UndeliveredWarned[signal / 64].fetch_or(bit) & bit) {
    return;
  }

  // strsignal() names only the standard signals, and logs about any other.
  desktop::base::logDebug("A handler for signal %d (%s) was installed, but nothing delivers it "
                          "here except raise() or kill() of this process (kernel/attention.md).",
                          signal, (signal < SIGCANCEL) ? strsignal(signal) : "real-time");
}
} // namespace

int Sysdeps<Sigaction>::operator()(int signal, const struct sigaction *action,
                                   struct sigaction *oldAction) {
  // Recorded, and for the attention signals passed to the kernel as the action for the event each
  // stands for. See <base/signal.h> for where handlers run.
  //
  // SIGKILL and SIGSTOP cannot be caught or ignored, as POSIX has it. A handler for a signal
  // nothing delivers is accepted, since the program may raise it.
  if (action && ((signal == SIGKILL) || (signal == SIGSTOP))) {
    return EINVAL;
  }

  if (!desktop::base::setSignalAction(signal, action, oldAction)) {
    return EINVAL;
  }

  if (action && !deliveredHere(signal)) {
    auto *handler = (action->sa_flags & SA_SIGINFO) ? reinterpret_cast<void *>(action->sa_sigaction)
                                                    : reinterpret_cast<void *>(action->sa_handler);
    if (handler && (handler != reinterpret_cast<void *>(SIG_DFL)) &&
        (handler != reinterpret_cast<void *>(SIG_IGN))) {
      noteUndelivered(signal);
    }
  }

  return 0;
}

// The calling thread's alternate stack, for handlers of the signals exceptions stand for; see
// library/base/faults.cpp.
int Sysdeps<Sigaltstack>::operator()(const stack_t *stack, stack_t *previous) {
  return desktop::base::setAlternateStack(stack, previous);
}

namespace {

// Whether a process with this ID is running, which says nothing about whether this one may act on
// it: listing processes is open to anyone, and an ID is not a handle.
bool processExists(pid_t pid) {
  desktop::ProcessListEntry entry{};
  size_t count = 1;
  if (failed(desktop::base::processList(static_cast<uint64_t>(pid), &entry, &count)) || !count) {
    return false;
  }
  return (entry.id == static_cast<uint64_t>(pid)) &&
         (entry.state != desktop::ProcessListState::kExited);
}

std::atomic<bool> UnreachableWarned = false;
std::atomic<bool> UnsentWarned = false;

// A process the Loader did not start, which this one cannot signal: EPERM if it exists, as POSIX
// has it for a process the caller lacks permission to signal, and ESRCH if it does not. Logged
// once, since a program sending a signal expects it to arrive.
int unreachable(pid_t pid, int signal) {
  if (!processExists(pid)) {
    return ESRCH;
  }
  if (!UnreachableWarned.exchange(true)) {
    desktop::base::logWarning("kill(%d, %d) refused: only programs the Loader started can be "
                              "signalled, not the kernel or the Loader (kernel/attention.md).",
                              static_cast<int>(pid), signal);
  }
  return EPERM;
}
} // namespace

// Signals a process raises at itself, and posts to the children it started (see
// base::signalChild) and, through the Loader, to any other program it started (see
// base::signalProgram), since a process ID is not a handle. raise() and abort() arrive here.
//
// Each process is its own process group, as getpgid reports, so zero and the negated ID of the
// calling process name it, and the negated ID of another names that process alone, as killpg() of
// a child's group reaches the child. -1, every process the caller may signal, is EPERM: ending
// every program at once is the Power service's stop (Loader.endPrograms).
//
// Raised at itself, a recorded handler runs on this thread before the call returns. An attention
// signal this thread holds is posted instead, to wait until it is released, and one with no
// handler is posted too, so the kernel's default ends the program as it would for a post from
// elsewhere. Otherwise the default applies, which is to ignore the signal or end the program;
// there is no core file and no parent to report to beyond the exit status.
int Sysdeps<Kill>::operator()(pid_t pid, int signal) {
  auto self = sysdep<GetPid>();
  if ((pid == 0) || (pid == -self)) {
    pid = self;
  }

  if (pid == -1) {
    return EPERM;
  }

  if (pid < 0) {
    pid = -pid;
  }

  if (pid != self) {
    const auto *spawn = desktop::base::spawnOperations();
    auto error =
        (spawn && spawn->signal) ? spawn->signal(static_cast<uint64_t>(pid), signal) : ESRCH;
    if (error == ESRCH) {
      return unreachable(pid, signal);
    }

    // A signal the process has nothing to receive with: EINVAL, an unsupported signal, as POSIX
    // has it. A refusal for a program this one may not signal, EPERM, the Loader logs.
    if ((error == EINVAL) && !UnsentWarned.exchange(true)) {
      desktop::base::logWarning("kill(%d, %d) refused: another process receives only SIGKILL and "
                                "the attention signals, and only a child is stopped and resumed "
                                "(kernel/attention.md).",
                                static_cast<int>(pid), signal);
    }
    return error;
  }

  // Zero asks only whether the process is there, and it is.
  if (!signal) {
    return 0;
  }

  struct sigaction current = {};
  if (!desktop::base::setSignalAction(signal, nullptr, &current)) {
    return EINVAL;
  }

  auto event = desktop::base::attentionEventOf(signal);
  if (event) {
    sigset_t held{};
    (void)desktop::base::holdSignals(SIG_BLOCK, nullptr, &held);
    if (sigismember(&held, signal) == 1) {
      (void)desktop::base::attentionPost(desktop::kCurrentProcess, event);
      return 0;
    }
  }

  if (desktop::base::deliverSignal(signal)) {
    return 0;
  }

  if ((current.sa_handler == SIG_IGN) || ignoredByDefault(signal)) {
    return 0;
  }

  if (event) {
    (void)desktop::base::attentionPost(desktop::kCurrentProcess, event);
    return 0;
  }

  // A program ended by writing to a pipe nobody reads has done nothing wrong: its reader finished
  // first, as `yes | head` intends. It ends quietly, as a shell treats it elsewhere.
  if (signal == SIGPIPE) {
    endBySignal(signal);
  }

  // Straight to the port, as for LibcLog: abort() calls this, and an aborting program cannot trust
  // the allocator or the RPC stack.
  char line[64];
  auto used = snprintf(line, sizeof(line), "Ended by signal %d.", signal);
  if (used > 0) {
    auto length =
        (static_cast<size_t>(used) < sizeof(line)) ? static_cast<size_t>(used) : sizeof(line) - 1;
    desktop::base::logToPort(desktop::base::LogLevel::kFatal, desktop::base::logTag(), line,
                             length);
  }

  // Raised as a software exception first, with the signal as its code, so a supervisor or crash
  // handler sees where the program ended with every thread's state. The process ends with the
  // usual status from here unless a handler resumes it, and then by the exit below. Raised from a
  // fault's handler, it carries where the fault was, which would otherwise be lost: the raise is in
  // the handler.
  uint64_t fault[2] = {};
  auto afterFault = desktop::base::faultBeingHandled(fault);
  desktop::base::exceptionRaise(static_cast<uint32_t>(signal), afterFault ? fault : nullptr,
                                desktop::signalledExitCode(signal));
  endBySignal(signal);
}

// Interval timers. ITIMER_REAL posts SIGALRM through the attention object when it expires (see
// library/base/alarm.cpp). ITIMER_VIRTUAL and ITIMER_PROF would expire on processor time, which
// the kernel counts but nothing watches for a deadline, and their SIGVTALRM and SIGPROF exist to
// interrupt whatever is running, which nothing here can: arming one is refused with ENOSYS rather
// than accepted and left silent. Disarming one, or asking for it, reports a timer that is not
// running.
namespace {

uint64_t nanosecondsOf(const struct timeval &time) {
  return nanosecondsOf(static_cast<uint64_t>(time.tv_sec),
                       static_cast<uint64_t>(time.tv_usec) * 1000);
}

struct timeval timevalOf(uint64_t nanoseconds) {
  struct timeval time{};
  time.tv_sec = static_cast<time_t>(nanoseconds / 1000000000ull);

  // Rounded up, so a timer with less than a microsecond left is not reported as disarmed.
  time.tv_usec = static_cast<suseconds_t>((nanoseconds % 1000000000ull + 999) / 1000);
  if (time.tv_usec == 1000000) {
    ++time.tv_sec;
    time.tv_usec = 0;
  }
  return time;
}

bool validTimeval(const struct timeval &time) {
  return (time.tv_sec >= 0) && (time.tv_usec >= 0) && (time.tv_usec < 1000000);
}

std::atomic<bool> ProcessorTimerRefused = false;
} // namespace

int Sysdeps<SetItimer>::operator()(int which, const struct itimerval *value,
                                   struct itimerval *old) {
  if (which != ITIMER_REAL && which != ITIMER_VIRTUAL && which != ITIMER_PROF) {
    return EINVAL;
  }
  if (!validTimeval(value->it_value) || !validTimeval(value->it_interval)) {
    return EINVAL;
  }

  auto armed = nanosecondsOf(value->it_value);
  if (which != ITIMER_REAL) {
    if (armed) {
      if (!ProcessorTimerRefused.exchange(true)) {
        desktop::base::logWarning("setitimer(%s) refused: processor-time timers are not supported, "
                                  "and nothing could deliver their signal (kernel/attention.md).",
                                  (which == ITIMER_PROF) ? "ITIMER_PROF" : "ITIMER_VIRTUAL");
      }
      return ENOSYS;
    }
    if (old) {
      *old = {};
    }
    return 0;
  }

  uint64_t oldValue = 0;
  uint64_t oldInterval = 0;
  if (auto error = desktop::base::setRealTimer(armed, nanosecondsOf(value->it_interval), &oldValue,
                                               &oldInterval)) {
    return error;
  }
  if (old) {
    old->it_value = timevalOf(oldValue);
    old->it_interval = timevalOf(oldInterval);
  }
  return 0;
}

int Sysdeps<GetItimer>::operator()(int which, struct itimerval *value) {
  if (which != ITIMER_REAL && which != ITIMER_VIRTUAL && which != ITIMER_PROF) {
    return EINVAL;
  }

  *value = {};
  if (which == ITIMER_REAL) {
    uint64_t left = 0;
    uint64_t interval = 0;
    desktop::base::realTimer(&left, &interval);
    value->it_value = timevalOf(left);
    value->it_interval = timevalOf(interval);
  }
  return 0;
}

// The contended path of every mlibc lock. The uncontended path is a compare-and-exchange that never
// gets here; a thread arriving here lost it and parks on the word.
int Sysdeps<FutexWait>::operator()(int *pointer, int expected, const struct timespec *time) {
  // A null time waits forever. Otherwise it is how long to wait, as with Linux's FUTEX_WAIT: every
  // caller in mlibc converts its absolute deadline first (time_absolute_to_relative), in the clock
  // the deadline is in, so it becomes a deadline on the monotonic clock here.
  uint64_t deadline = desktop::kDeadlineNever;
  if (time) {
    if (time->tv_sec < 0 || time->tv_nsec < 0 || time->tv_nsec >= 1000000000l) {
      return EINVAL;
    }

    if (auto error = deadlineAfter(nanosecondsOf(static_cast<uint64_t>(time->tv_sec),
                                                 static_cast<uint64_t>(time->tv_nsec)),
                                   &deadline)) {
      return error;
    }
  }

  // A lock's word is its owner's thread ID with this bit set while anyone waits, in mlibc's own
  // locks and in a pthread_mutex_t, so the kernel can keep the owner running
  // (kernel/scheduling.md#lock-owners). Every other word mlibc waits on is a count, a sequence or a
  // flag. One of those with the bit set is taken for a lock's too: what is left is no thread's ID,
  // or at worst that of another thread of this process, which is then raised to a level this one
  // already runs at.
  auto word = static_cast<uint32_t>(expected);
  auto owner = (word & __mlibc_mutex::mutex_waiters_bit) ? (word & __mlibc_mutex::mutex_owner_mask)
                                                         : desktop::kNoFutexOwner;
  auto error = desktop::base::futexWait(pointer, expected, deadline, owner);
  return (error == desktop::SystemCallError::kSuccess) ? 0 : static_cast<int>(error);
}

int Sysdeps<FutexWake>::operator()(int *pointer, bool all) {
  auto error = desktop::base::futexWake(pointer, all ? SIZE_MAX : 1);
  return (error == desktop::SystemCallError::kSuccess) ? 0 : static_cast<int>(error);
}
} // namespace mlibc

// madvise belongs to mlibc's Linux option, which is not built here, so its entry point is provided
// beside its sysdep as ioctl's is below. abi-bits/vm-flags.h declares it.
extern "C" int madvise(void *address, size_t size, int advice) {
  if (auto error = mlibc::sysdep<Madvise>(address, size, advice)) {
    errno = error;
    return -1;
  }
  return 0;
}

// memfd_create belongs to the same option, and is provided the same way.
extern "C" int memfd_create(const char *name, unsigned int flags) {
  int descriptor = -1;
  if (auto error = mlibc::sysdep<MemfdCreate>(name, static_cast<int>(flags), &descriptor)) {
    errno = error;
    return -1;
  }
  return descriptor;
}

// This system's own calls for saving and cloning files; see <sys/exchange.h>.
extern "C" int fdraft(int descriptor) {
  const auto *files = desktop::base::fileOperations();
  int copy = -1;
  auto error = files ? files->draft(descriptor, &copy) : ENOSYS;
  if (error) {
    errno = error;
    return -1;
  }
  return copy;
}

extern "C" int fexchange(int descriptor, int other) {
  const auto *files = desktop::base::fileOperations();
  auto error = files ? files->exchange(descriptor, other) : ENOSYS;
  if (error) {
    errno = error;
    return -1;
  }
  return 0;
}

// copy_file_range belongs to the Linux option too, and is provided the same way as memfd_create.
extern "C" ssize_t copy_file_range(int from, off_t *fromOffset, int into, off_t *intoOffset,
                                   size_t size, unsigned int flags) {
  if (flags || (fromOffset && (*fromOffset < 0)) || (intoOffset && (*intoOffset < 0))) {
    errno = EINVAL;
    return -1;
  }
  auto fromStart = static_cast<uint64_t>(fromOffset ? *fromOffset : 0);
  auto intoStart = static_cast<uint64_t>(intoOffset ? *intoOffset : 0);
  uint64_t copied = 0;
  const auto *files = desktop::base::fileOperations();
  auto error = files ? files->copyRange(from, fromOffset ? &fromStart : nullptr, into,
                                        intoOffset ? &intoStart : nullptr,
                                        std::min(size, static_cast<size_t>(INT64_MAX)), &copied)
                     : ENOSYS;
  if (error) {
    errno = error;
    return -1;
  }
  if (fromOffset) {
    *fromOffset += static_cast<off_t>(copied);
  }
  if (intoOffset) {
    *intoOffset += static_cast<off_t>(copied);
  }
  return static_cast<ssize_t>(copied);
}

extern "C" int fclone(int descriptor, int from) {
  const auto *files = desktop::base::fileOperations();
  auto error = files ? files->clone(descriptor, from) : ENOSYS;
  if (error) {
    errno = error;
    return -1;
  }
  return 0;
}

// ioctl belongs to mlibc's optional glibc layer, which is not built here. zsh uses terminal window
// sizing directly, so this provides the one entry point beside its sysdep rather than enabling that
// whole layer.
extern "C" int ioctl(int fd, unsigned long request, ...) {
  va_list arguments;
  va_start(arguments, request);
  auto *argument = va_arg(arguments, void *);
  va_end(arguments);

  int result = 0;
  if (auto error = mlibc::sysdep<Ioctl>(fd, request, argument, &result)) {
    errno = error;
    return -1;
  }
  return result;
}
