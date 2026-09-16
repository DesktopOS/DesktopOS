/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   C library system dependencies
 *   Desktop Base Library
 **********************************************************/
#include <abi-bits/errno.h>
#include <abi-bits/vm-flags.h>
#include <base/files.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/pageset.h>
#include <base/signal.h>
#include <base/spawn.h>
#include <base/system/debug.h>
#include <base/system/futex.h>
#include <base/system/process.h>
#include <base/system/random.h>
#include <base/system/system.h>
#include <base/system/thread.h>
#include <base/system/time.h>
#include <base/system/vmar.h>
#include <bits/ensure.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/allocator.hpp>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <tcb.h>
#include <termios.h>
#include <unistd.h>

// The bottom of mlibc. Every one of these is reached through mlibc::sysdep<Tag>, and each returns
// zero or a positive errno -- never setting errno itself, which mlibc does from the value returned.
// Results come back through out parameters.
//
// The system calls underneath have the same shape: SystemCallError is an errno, and a result is an
// out parameter there too. So each of these is the cast below and a pointer handed one level down.
// That is the whole reason common-include/base/system numbers its errors the way mlibc does rather
// than inventing codes of its own.
//
// The calls are qualified in full because this file is inside namespace mlibc, where an unqualified
// name would find mlibc's own before reaching for the enclosing scope.
namespace {

using desktop::SystemCallError;

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

int errorOf(SystemCallError error) { return static_cast<int>(error); }

// What a program's exit status is when a signal ended it, which is the shell's convention and the
// only one anything here reports a signal through.
constexpr int kSignalExitBase = 128;

// The signals whose default action is to do nothing. Everything else defaults to ending the
// program, which is what Kill below takes an unhandled signal to mean.
bool ignoredByDefault(int signal) {
  switch (signal) {
  case SIGCHLD:
  case SIGCONT:
  case SIGURG:
  case SIGWINCH:
    return true;
  default:
    return false;
  }
}

bool permissionsOf(int protection, desktop::MemoryPermissions &permissions) {
  switch (protection) {
  case PROT_NONE:
    permissions = desktop::MemoryPermissions::kNoAccess;
    return true;
  case PROT_READ:
    permissions = desktop::MemoryPermissions::kRead;
    return true;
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

void Sysdeps<LibcPanic>::operator()() {
  sysdep<LibcLog>("!!! mlibc panic !!!");
  sysdep<Exit>(1);
  __builtin_trap();
}

void Sysdeps<LibcLog>::operator()(const char *message) {
  // Straight to the debug port rather than through Write and whatever a descriptor turns out to be.
  // This is mlibc talking about itself, which is a log line by every part of the definition in
  // services/output.md -- and it is reached from panics and from the allocator, where a table of
  // function pointers into the RPC stack is the last thing that should be trusted to work.
  //
  // Formatted like every other line rather than written raw, because a panic that does not say
  // which program panicked is a panic nobody can act on. logToPort consults no filter, so a line
  // mlibc decided to print is printed.
  desktop::base::logToPort(desktop::base::LogLevel::kFatal, desktop::base::logTag(), message,
                           strlen(message));
}

// The process and not only the calling thread. This is where the C library's exit ends up, and
// exit ends a program: a process left running with its C library shut down under it could do
// nothing useful, and returning from main is the ordinary way a program reaches here.
void Sysdeps<Exit>::operator()(int status) { desktop::base::processExit(status); }

pid_t Sysdeps<GetPid>::operator()() {
  uint64_t id = 0;
  uint64_t parent = 0;
  if (failed(desktop::base::processGetIds(desktop::kCurrentProcess, &id, &parent))) {
    sysdep<LibcPanic>();
  }
  return static_cast<pid_t>(id);
}

pid_t Sysdeps<GetPpid>::operator()() {
  uint64_t id = 0;
  uint64_t parent = 0;
  if (failed(desktop::base::processGetIds(desktop::kCurrentProcess, &id, &parent))) {
    sysdep<LibcPanic>();
  }
  return static_cast<pid_t>(parent);
}

uid_t Sysdeps<GetUid>::operator()() { return 0; }
uid_t Sysdeps<GetEuid>::operator()() { return 0; }
gid_t Sysdeps<GetGid>::operator()() { return 0; }
gid_t Sysdeps<GetEgid>::operator()() { return 0; }

int Sysdeps<GetHostname>::operator()(char *buffer, size_t size) {
  constexpr const char *kName = "desktop";
  if (size <= strlen(kName)) {
    return ENAMETOOLONG;
  }
  strcpy(buffer, kName);
  return 0;
}

int Sysdeps<GetLoginR>::operator()(char *buffer, size_t size) {
  constexpr const char *kName = "root";
  if (size <= strlen(kName)) {
    return ERANGE;
  }
  strcpy(buffer, kName);
  return 0;
}

int Sysdeps<GetPgid>::operator()(pid_t pid, pid_t *group) {
  *group = pid ? pid : sysdep<GetPid>();
  return 0;
}

int Sysdeps<SetPgid>::operator()(pid_t, pid_t) { return 0; }

int Sysdeps<GetRusage>::operator()(int, struct rusage *usage) {
  *usage = {};
  return 0;
}

// waitpid(), over what library/base-cpp/spawn.cpp started.
//
// Only a child this process launched, and only by its own id: there is no process tree to walk
// here and no group to wait on, so -1 -- "any child" -- is not answerable and neither is a
// negative group. That is enough for what asks: subprocess waits for the pid fork_exec gave it.
//
// A child is collected once. The second wait on the same one is ECHILD, which is what tells a
// caller it has already reaped it rather than leaving it waiting for an end that has been and
// gone.
int Sysdeps<Waitpid>::operator()(pid_t pid, int *status, int flags, struct rusage *usage,
                                 pid_t *ended) {
  if (pid <= 0) {
    return ECHILD;
  }

  // WUNTRACED and WCONTINUED report a child that stopped or resumed, and nothing here stops one.
  // Refused rather than ignored: a caller asking to be told about something that cannot happen is
  // a caller whose wait would never return for the reason it expected.
  if (flags & ~WNOHANG) {
    return EINVAL;
  }

  const auto *spawn = desktop::base::spawnOperations();
  if (!spawn || !spawn->wait) {
    return ENOSYS;
  }

  uint64_t endedId = 0;
  int code = 0;
  if (auto error = spawn->wait(static_cast<uint64_t>(pid), !(flags & WNOHANG), &endedId, &code)) {
    return error;
  }

  if (usage) {
    *usage = {};
  }
  if (status) {
    *status = code;
  }

  *ended = static_cast<pid_t>(endedId);
  return 0;
}

int Sysdeps<Pipe>::operator()(int *descriptors, int flags) {
  // O_CLOEXEC is the only flag pipe2() is asked for that means anything, and it means nothing
  // here: nothing execs, so there is no moment at which a descriptor would be closed. Accepted
  // and ignored rather than refused, since a caller asking for it is asking for the behaviour it
  // already has. O_NONBLOCK is refused instead, because a pipe that a caller believes will not
  // block and that does is worse than one it was told it could not have.
  if (flags & ~O_CLOEXEC) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  return (files && files->pipe) ? files->pipe(descriptors) : ENOSYS;
}

int Sysdeps<Poll>::operator()(struct pollfd *fds, nfds_t count, int timeout, int *numEvents) {
  if (timeout < -1) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files || !files->readiness) {
    return ENOSYS;
  }

  time_t startedSeconds = 0;
  long startedNanos = 0;
  if (timeout > 0) {
    if (auto error = sysdep<ClockGet>(CLOCK_MONOTONIC, &startedSeconds, &startedNanos)) {
      return error;
    }
  }

  while (true) {
    int readyCount = 0;
    for (nfds_t index = 0; index < count; ++index) {
      auto &entry = fds[index];
      entry.revents = 0;
      if (entry.fd < 0) {
        continue;
      }

      bool readable = false;
      bool writable = false;
      auto error = files->readiness(entry.fd, &readable, &writable);
      if (error == EBADF) {
        entry.revents = POLLNVAL;
      } else if (error) {
        return error;
      } else {
        if (readable && (entry.events & POLLIN)) {
          entry.revents |= POLLIN;
        }
        if (writable && (entry.events & POLLOUT)) {
          entry.revents |= POLLOUT;
        }
      }

      if (entry.revents) {
        ++readyCount;
      }
    }

    if (readyCount || !timeout) {
      *numEvents = readyCount;
      return 0;
    }

    long waitNanos = 1000000;
    if (timeout > 0) {
      time_t nowSeconds = 0;
      long nowNanos = 0;
      if (auto error = sysdep<ClockGet>(CLOCK_MONOTONIC, &nowSeconds, &nowNanos)) {
        return error;
      }

      auto elapsedNanos = static_cast<int64_t>(nowSeconds - startedSeconds) * 1000000000ll +
                          (nowNanos - startedNanos);
      auto leftNanos = static_cast<int64_t>(timeout) * 1000000ll - elapsedNanos;
      if (leftNanos <= 0) {
        *numEvents = 0;
        return 0;
      }
      if (leftNanos < waitNanos) {
        waitNanos = static_cast<long>(leftNanos);
      }
    }

    time_t seconds = 0;
    if (auto error = sysdep<Sleep>(&seconds, &waitNanos)) {
      return error;
    }
  }
}

// select(), which is poll() with the descriptors written down as bitmaps rather than as a list.
//
// Implemented over the sysdep above rather than beside it: the waiting, the timeout arithmetic and
// the readiness question are all one loop, and a second copy of them is a second thing to get
// wrong. What is left here is the conversion, which is what the two calls actually differ by.
//
// The signal mask is ignored. Nothing here delivers a signal asynchronously -- see
// user-include/base/signal.h -- so there is no window between unblocking and waiting for one to
// arrive in, which is the whole reason pselect takes a mask.
int Sysdeps<Pselect>::operator()(int count, fd_set *readSet, fd_set *writeSet, fd_set *exceptSet,
                                 const struct timespec *timeout, const sigset_t *, int *numEvents) {
  if ((count < 0) || (count > FD_SETSIZE)) {
    return EINVAL;
  }

  // One entry per descriptor named in any of the three sets. Bounded by FD_SETSIZE, which is what
  // an fd_set can hold, so this cannot be asked for more than it has room for.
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

    // An exception is something no file here can report, so a descriptor named only in the third
    // set is watched for nothing and simply never fires. Being in the set still has to make it a
    // descriptor that exists, though, which is what POLLNVAL below answers.
    if (!events && !(exceptSet && FD_ISSET(descriptor, exceptSet))) {
      continue;
    }

    entries[used] = {.fd = descriptor, .events = events, .revents = 0};
    descriptors[used] = descriptor;
    ++used;
  }

  // poll() counts in milliseconds and rounds a shorter wait up to one, so that a timeout small
  // enough to truncate to zero does not silently become a poll that never waits.
  int milliseconds = -1;
  if (timeout) {
    if ((timeout->tv_sec < 0) || (timeout->tv_nsec < 0) || (timeout->tv_nsec >= 1000000000l)) {
      return EINVAL;
    }

    auto total = static_cast<int64_t>(timeout->tv_sec) * 1000ll + (timeout->tv_nsec / 1000000l);
    if (!total && timeout->tv_nsec) {
      total = 1;
    }
    milliseconds = (total > INT_MAX) ? INT_MAX : static_cast<int>(total);
  }

  int polled = 0;
  if (auto error = sysdep<Poll>(entries, used, milliseconds, &polled)) {
    return error;
  }

  // Rebuilt rather than cleared in place: select reports by leaving only the ready descriptors
  // set, and a caller's sets are its input as well as its output.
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

    // POLLHUP and POLLERR are readable as far as select is concerned: a caller told a descriptor
    // has ended has to read it to find that out.
    if (readSet && FD_ISSET(descriptor, readSet) && (revents & (POLLIN | POLLHUP | POLLERR))) {
      FD_SET(descriptor, &readReady);
      counted = true;
    }
    if (writeSet && FD_ISSET(descriptor, writeSet) && (revents & (POLLOUT | POLLERR))) {
      FD_SET(descriptor, &writeReady);
      counted = true;
    }

    // A descriptor that is not one is an error for select rather than a report about it, which is
    // the one place the two calls disagree about more than spelling.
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

// What sysconf() answers, for the numbers this system knows better than mlibc's table does.
//
// EINVAL is not a failure here: mlibc reads it as "the sysdep has nothing to say about this one"
// and falls through to its own static values. So this answers the few questions the kernel can
// answer properly and leaves the rest alone, rather than reimplementing a table that already
// exists.
//
// Without it mlibc says one processor and logs a warning in red for every call, on a machine that
// may be running four.
int Sysdeps<Sysconf>::operator()(int number, long *result) {
  switch (number) {
  case _SC_NPROCESSORS_CONF:
  case _SC_NPROCESSORS_ONLN: {
    // The whole array, because `reported` comes back capped at `count`: asking about one processor
    // is answered with one however many there are.
    desktop::SystemProcessorInfo processors[desktop::kMaxProcessorInfoCount];
    uint64_t upMicroseconds = 0;
    size_t reported = 0;
    auto queried = desktop::base::systemProcessorInfo(processors, desktop::kMaxProcessorInfoCount,
                                                      &upMicroseconds, &reported);
    if (failed(queried)) {
      return errorOf(queried);
    }

    *result = static_cast<long>(reported);
    return 0;
  }

  case _SC_CLK_TCK:
    // What the unit of times() is. The kernel counts in microseconds -- getMonotonicTicks and
    // every uptime beside it -- so this is the machine's rate rather than a number picked to fill
    // the gap, which is what mlibc's own table calls it while logging a warning in red for each
    // call. Python asks once per process_time(), so a prompt sitting in a loop makes a wall of
    // them.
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

int Sysdeps<Sigprocmask>::operator()(int, const sigset_t *, sigset_t *oldMask) {
  // Signal delivery is not present yet, so the effective mask is always empty.
  if (oldMask) {
    *oldMask = {};
  }
  return 0;
}

int Sysdeps<Times>::operator()(struct tms *times, clock_t *elapsed) {
  *times = {};
  *elapsed = 0;
  return 0;
}

int Sysdeps<Uname>::operator()(struct utsname *name) {
  *name = {};
  strcpy(name->sysname, "DesktopOS");
  strcpy(name->nodename, "desktop");
  strcpy(name->release, "0");
  strcpy(name->version, "0");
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
    auto error = files->write(fd, buffer, size, &moved);
    if (!error) {
      *written = static_cast<ssize_t>(moved);
    }

    return error;
  }

  // No file library linked, so there is no descriptor table and nothing that could be a console.
  // The debug port is what is left, and it is the honest destination: a program that cannot reach a
  // console is a program whose output is only ever going to be read as part of the log.
  //
  // A local rather than the caller's pointer: mlibc counts in ssize_t and the call counts in
  // size_t, and the kernel is not writing through a pointer of a width it was not given.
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

  // Totalled before anything is written, because writev() is one operation to its caller and a
  // length that overflows a return value must not leave the earlier vectors written.
  size_t total = 0;
  for (int index = 0; index < count; ++index) {
    if (vectors[index].iov_len > static_cast<size_t>(SSIZE_MAX) - total) {
      return EINVAL;
    }
    total += vectors[index].iov_len;
  }

  // Gathered into one buffer rather than written a vector at a time. A write here is a round trip
  // to whoever serves the descriptor, and a caller with many short vectors -- toybox's yes(1) hands
  // over 256 of six bytes -- would turn one pipe write into hundreds of them.
  char gathered[4096];
  size_t filled = 0;
  *written = 0;

  for (int index = 0; index < count; ++index) {
    const auto *source = static_cast<const char *>(vectors[index].iov_base);
    auto remaining = vectors[index].iov_len;

    // Once around even for an empty vector, so that a trailing one still writes what is held.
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
          // POSIX reports bytes already transferred instead of an error discovered afterwards.
          return *written ? 0 : error;
        }

        *written += moved;

        // A short write is where the operation stops: what follows it was never offered.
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
    // The debug port everything falls back to is not seekable and is written a line at a time, so
    // saying it is a terminal is what gets stdio to line buffer rather than hold a program's output
    // until it exits.
    return ((fd == 1) || (fd == 2)) ? 0 : ENOTTY;
  }

  desktop::base::FileInformation information;
  if (auto error = files->measure(fd, nullptr, true, &information)) {
    return error;
  }

  return (information.kind == desktop::base::FileKind::kCharacter) ? 0 : ENOTTY;
}

int Sysdeps<TcbSet>::operator()(void *pointer) {
  // mlibc hands this the control block, not the thread pointer. Which of the two the register holds
  // is the architecture's business -- the same address on variant II, sizeof(Tcb) past it less the
  // reserved header on variant I -- and arch/<cpu_family>/tcb.h is where that is decided.
  auto result =
      desktop::base::setThreadPointer(desktop::base::threadPointerFor(static_cast<Tcb *>(pointer)));

  if (failed(result)) {
    return errorOf(result);
  }

  if (static_cast<Tcb *>(pointer)->tid) {
    allocatorThreadInit();
  }
  return 0;
}

int Sysdeps<AnonAllocate>::operator()(size_t size, void **pointer) {
  // The kernel backs the range with freshly zeroed pages, which mlibc requires: the thread control
  // block, the dynamic thread vector and the .tbss part of thread local storage are all allocated
  // through here and are never written before they are read. A page is produced when it is first
  // touched rather than now, and it is zero when it arrives either way.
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

// A file descriptor's pages, placed. `offset` is where in the file the mapping begins, which the
// pageset's own window has to be added to: a file of the boot archive is a window onto the one
// pageset every file of it shares.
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

  // Closed however this ends. The table handed over a duplicate precisely so that a mapping and the
  // descriptor it came from can outlive one another.
  desktop::base::Pageset owned(desktop::base::PagesetRef(pages, 0));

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

  // Read-only however the caller asked, for a private mapping: the copy-on-write below is what
  // makes it writable, and a private mapping of a writable window is refused -- a copy of something
  // else can still write to would quietly stop showing those writes.
  //
  // A shared mapping asks for what the caller asked for. Where that is writable, the pages are the
  // cache and there is nothing else for it to be: a write through it is a write to the file, which
  // the file system is asked about at the first store to each page.
  auto isPrivate = (flags & MAP_PRIVATE) != 0;
  request.protection =
      static_cast<long>(isPrivate ? desktop::MemoryPermissions::kRead : permissions);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = pages;
  request.pagesetOffset = static_cast<size_t>(start);

  uintptr_t placed = 0;
  if (auto error = desktop::base::vmarMap(&request, &placed); failed(error)) {
    return errorOf(error);
  }

  if (isPrivate) {
    uintptr_t made = 0;
    if (auto error =
            desktop::base::vmarAlloc(vmar, placed, rounded, static_cast<long>(permissions), &made);
        failed(error)) {
      desktop::base::vmarFree(vmar, placed, rounded);
      return errorOf(error);
    }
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

  // A file, which is a pageset: what mmap has to do is place that pageset's pages at some
  // addresses, and that is what vmarMap is. MAP_PRIVATE goes one step further and allocates over
  // the mapping, which is the copy-on-write that vmarAlloc documents and that the Loader already
  // uses to place a writable segment of an image.
  if (!(flags & MAP_ANONYMOUS) && (fd >= 0)) {
    return mapFile(fd, hint, size, offset, permissions, flags, window);
  }

  if (!(flags & MAP_ANONYMOUS)) {
    return ENOSYS;
  }

  auto requested = reinterpret_cast<uintptr_t>(hint);
  if (flags & MAP_FIXED) {
    constexpr size_t kPageSize = 0x1000;
    if (!requested || (requested % kPageSize)) {
      return EINVAL;
    }

    // MAP_FIXED replaces whatever occupies the exact range. vmarAlloc deliberately preserves
    // existing local mappings, so make these addresses free before asking it to place the new
    // mapping. Protection was validated above so an invalid value never destroys the old range.
    auto released = desktop::base::release(requested, size);
    if (failed(released)) {
      return errorOf(released);
    }
  }

  uintptr_t start = 0;
  auto result = desktop::base::allocate(requested, size, permissions, &start);

  // The hint is what mmap says it is: a preference, unless MAP_FIXED makes it a requirement. It can
  // only ever be met when it lands inside the reservation this process allocates from, so a hint
  // that came from somewhere else is dropped rather than turned into a failure.
  if (failed(result) && requested && !(flags & MAP_FIXED)) {
    result = desktop::base::allocate(0, size, permissions, &start);
  }

  if (failed(result)) {
    return errorOf(result);
  }

  *window = reinterpret_cast<void *>(start);
  return 0;
}

int Sysdeps<VmUnmap>::operator()(void *pointer, size_t size) {
  auto result = desktop::base::release(reinterpret_cast<uintptr_t>(pointer), size);

  return failed(result) ? errorOf(result) : 0;
}

int Sysdeps<VmProtect>::operator()(void *pointer, size_t size, int prot) {
  desktop::MemoryPermissions permissions;
  if (!permissionsOf(prot, permissions)) {
    return EINVAL;
  }

  auto result = desktop::base::protect(reinterpret_cast<uintptr_t>(pointer), size, permissions);

  return failed(result) ? errorOf(result) : 0;
}

int Sysdeps<ClockGet>::operator()(int clock, time_t *secs, long *nanos) {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;

  auto result = desktop::base::clockGet(clock, &seconds, &nanoseconds);

  if (failed(result)) {
    return errorOf(result);
  }

  *secs = static_cast<time_t>(seconds);
  *nanos = static_cast<long>(nanoseconds);
  return 0;
}

// Retained creation mask for umask(). File creation does not apply POSIX mode bits.
mode_t currentUmask = 022;

int Sysdeps<Umask>::operator()(mode_t mode, mode_t *old) {
  *old = currentUmask;
  currentUmask = mode & 0777;
  return 0;
}

// Sleep on a private futex word until the deadline. Round sub-microsecond delays
// up and retry spurious wakeups. Signals do not interrupt this wait.
int Sysdeps<Sleep>::operator()(time_t *secs, long *nanos) {
  if (*secs < 0 || *nanos < 0 || *nanos >= 1000000000l) {
    return EINVAL;
  }

  int64_t remaining = (static_cast<int64_t>(*secs) * 1000000ll) + ((*nanos + 999) / 1000);
  if (remaining <= 0) {
    return 0;
  }

  // The monotonic clock rather than the real time one: a sleep is a duration, and nothing about it
  // should change if somebody sets the date.
  struct timespec start = {};
  if (clock_gettime(CLOCK_MONOTONIC, &start)) {
    return EINVAL;
  }

  int word = 0;
  while (true) {
    auto error = desktop::base::futexWait(&word, 0, remaining);
    if (error == desktop::SystemCallError::kTimedOut) {
      return 0;
    }

    if (error != desktop::SystemCallError::kSuccess) {
      return static_cast<int>(error);
    }

    struct timespec now = {};
    if (clock_gettime(CLOCK_MONOTONIC, &now)) {
      return EINVAL;
    }

    auto elapsed =
        ((now.tv_sec - start.tv_sec) * 1000000ll) + ((now.tv_nsec - start.tv_nsec) / 1000ll);
    remaining -= elapsed;
    if (remaining <= 0) {
      return 0;
    }

    start = now;
  }
}

// Everything below goes through the table in <base/files.h>, which whichever library provides files
// installs before a program's own code runs.
//
// It has to be a table rather than a call. Reaching a file system means a Cap'n Proto client on an
// executor, and both are linked above this library rather than in it -- so a program that links no
// file library leaves the table empty and gets the ENOSYS these used to return outright. Write is
// not among them, the console not being reached through a descriptor.
int Sysdeps<Open>::operator()(const char *pathname, int flags, mode_t mode, int *fd) {
  // The mode is ignored, and will be until there are file system permissions for it to set. A file
  // created here is as writable as the volume it is on.
  (void)mode;

  const auto *files = desktop::base::fileOperations();
  return files ? files->open(pathname, flags, fd) : ENOSYS;
}

// openat(), which is how anything that walks a tree opens what it is about to descend into --
// toybox's lib/dirtree.c is the caller that matters. The mode is ignored for the reason Open
// ignores it.
int Sysdeps<Openat>::operator()(int dirfd, const char *path, int flags, mode_t mode, int *fd) {
  (void)mode;

  const auto *files = desktop::base::fileOperations();
  return files ? files->openAt(dirfd, path, flags, fd) : ENOSYS;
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

  long moved = 0;
  auto error = files->read(fd, buffer, count, &moved);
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
      // Like writev(), report a successful partial operation if an error follows transferred data.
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
  switch (desktop::base::randomRead(buffer, length, -1)) {
  case desktop::SystemCallError::kSuccess:
    return 0;
  case desktop::SystemCallError::kAccess:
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

  // ESPIPE rather than ENOSYS for a program with no file library: the console is then the only
  // thing open and it is not seekable, and mlibc's stdio asks this of every stream to decide
  // whether it can be buffered by position.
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

  // Three of the four targets. `path` is a path on its own, `fd` is a descriptor on its own, and
  // `fd_path` is a path resolved against a descriptor -- which is fstatat(), and what a directory
  // walk calls once per entry. `none` names nothing and has no answer.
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

  // What there is to say. There are still no owners, so the fields that would carry them are left
  // as zero rather than invented -- a program that reads one gets a value that is obviously
  // nothing rather than one that looks like an answer.
  *statbuf = {};
  statbuf->st_dev = static_cast<dev_t>(information.device);

  // The write bit follows what the format said, and the rest does not: there is no ownership here,
  // so the mode is what anybody may do rather than what somebody may.
  auto writable = information.readOnly ? 0u : 0222u;

  switch (information.kind) {
  case desktop::base::FileKind::kDirectory:
    statbuf->st_mode = static_cast<mode_t>(S_IFDIR | 0555);
    break;

  case desktop::base::FileKind::kCharacter:
    statbuf->st_mode = static_cast<mode_t>(S_IFCHR | 0666);
    break;

  case desktop::base::FileKind::kRegular:
    statbuf->st_mode = static_cast<mode_t>(S_IFREG | 0444 | writable);
    break;

  case desktop::base::FileKind::kSymbolic:
    statbuf->st_mode = static_cast<mode_t>(S_IFLNK | 0777);
    break;

  // A stream that is not a terminal: a pipe, or one end of something somebody else is holding.
  // S_IFIFO rather than S_IFCHR is what stops isatty() saying yes to a pipe.
  case desktop::base::FileKind::kFifo:
    statbuf->st_mode = static_cast<mode_t>(S_IFIFO | 0666);
    break;
  }

  // One time in three fields. FAT records when a file was written, and separately the date it was
  // last read and the time it was created; the read date has no time of day and neither is what a
  // caller asking for st_mtim wants, so the written time answers for all three rather than two of
  // them being made up. A format that records none leaves these zero, which is "unknown" and not
  // 1970 -- ls prints an epoch date for it either way, and that is the format's fault rather than
  // something to invent a value over.
  auto seconds = static_cast<time_t>(information.modified);
  statbuf->st_mtim = {seconds, 0};
  statbuf->st_atim = {seconds, 0};
  statbuf->st_ctim = {seconds, 0};

  // The number that says two names are the same thing. Zero for a format that does not number
  // what it holds -- and a caller comparing two zeroes concludes they are the same file, which is
  // the failure this stayed zero long enough to cause: zsh works out its own working directory by
  // comparing stat(".") against stat($HOME).
  statbuf->st_ino = static_cast<ino_t>(information.inode);

  statbuf->st_size = static_cast<off_t>(information.size);
  statbuf->st_nlink = 1;
  statbuf->st_blksize = 0x1000;
  statbuf->st_blocks = static_cast<blkcnt_t>((information.size + 511) / 512);
  return 0;
}

// How much room the volume holding a name has, which is what df reads.
//
// mlibc declares these and falls through to ENOSYS without them, so this is the whole of what
// statvfs() needed. The file library answers, because which volume a path is on is a question only
// the mount table answers and reaching it means an RPC client -- see the note on FileOperations.
//
// f_bavail equals f_bfree: there is no reserve here, so what is free and what an unprivileged
// caller may use are the same number. f_ffree is zero rather than invented -- no format here has a
// fixed number of objects to have any left.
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

int Sysdeps<Access>::operator()(const char *path, int mode) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->access(path, mode) : ENOSYS;
}

// Changing what is there, all of it through the same table. See services/files.md.
int Sysdeps<Ftruncate>::operator()(int fd, size_t size) {
  const auto *files = desktop::base::fileOperations();
  return files ? files->resize(fd, nullptr, size) : ENOSYS;
}

int Sysdeps<Truncate>::operator()(const char *path, off_t length) {
  if (length < 0) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  return files ? files->resize(-1, path, static_cast<uint64_t>(length)) : ENOSYS;
}

// unlink() and unlinkat(), which are one call: the flag says which of the two things a name may be
// is expected, and rmdir() comes through here as well as through Rmdir below.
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
  (void)mode;

  const auto *files = desktop::base::fileOperations();
  return files ? files->makeDirectory(AT_FDCWD, path) : ENOSYS;
}

int Sysdeps<Mkdirat>::operator()(int dirfd, const char *path, mode_t mode) {
  (void)mode;

  const auto *files = desktop::base::fileOperations();
  return files ? files->makeDirectory(dirfd, path) : ENOSYS;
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

// The mounted formats do not store Unix ownership or permission bits. These calls therefore
// validate their target and otherwise succeed without recording anything, which lets preservation
// code copy ordinary files without pretending a value will be recovered later.
int Sysdeps<Chmod>::operator()(const char *path, mode_t mode) {
  (void)mode;

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  desktop::base::FileInformation information;
  return files->measure(-1, path, true, &information);
}

int Sysdeps<Fchmod>::operator()(int fd, mode_t mode) {
  (void)mode;

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  desktop::base::FileInformation information;
  return files->measure(fd, nullptr, true, &information);
}

int Sysdeps<Fchmodat>::operator()(int fd, const char *path, mode_t mode, int flags) {
  (void)mode;

  if (flags & ~AT_SYMLINK_NOFOLLOW) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  desktop::base::FileInformation information;
  return files->measureAt(fd, path, !(flags & AT_SYMLINK_NOFOLLOW), &information);
}

int Sysdeps<Fchownat>::operator()(int fd, const char *path, uid_t owner, gid_t group, int flags) {
  (void)owner;
  (void)group;

  if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) {
    return EINVAL;
  }

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  desktop::base::FileInformation information;
  if (path && *path) {
    return files->measureAt(fd, path, !(flags & AT_SYMLINK_NOFOLLOW), &information);
  }
  if (!(flags & AT_EMPTY_PATH)) {
    return ENOENT;
  }

  return files->measure(fd, nullptr, true, &information);
}

int Sysdeps<Faccessat>::operator()(int dirfd, const char *path, int mode, int flags) {
  (void)flags;

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  // Against the working directory only, because access() takes a path and there is no slot in the
  // table that resolves one against a descriptor for it. A walk that checks permissions relative to
  // a directory it holds is the caller this would need, and nothing does that yet.
  if ((dirfd != AT_FDCWD) && path && (path[0] != '/')) {
    return ENOSYS;
  }

  return files->access(path, mode);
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

  // Both values are validated even though access time is not stored. UTIME_NOW and UTIME_OMIT are
  // values of tv_nsec; tv_sec is deliberately ignored for either one.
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

int Sysdeps<Fcntl>::operator()(int fd, int request, va_list args, int *result) {
  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  switch (request) {
  case F_DUPFD:
  case F_DUPFD_CLOEXEC:
    return files->duplicate(fd, va_arg(args, int), result);
  case F_GETFD:
    *result = 0;
    return 0;
  case F_SETFD:
    (void)va_arg(args, int);
    *result = 0;
    return 0;
  case F_GETFL:
    return files->statusFlags(fd, result);
  case F_SETFL:
    (void)va_arg(args, int);
    *result = 0;
    return 0;
  default:
    return EINVAL;
  }
}

int Sysdeps<Tcgetattr>::operator()(int fd, struct termios *attr) {
  if (sysdep<Isatty>(fd)) {
    return ENOTTY;
  }

  // The three flags the console implements, asked of the console. Everything else is what a
  // terminal here always is, and a program that reads the mode, changes one of the three and writes
  // it back gets exactly the change it asked for -- see services/terminal.md.
  desktop::base::TerminalSettings mode;
  const auto *files = desktop::base::fileOperations();
  if (files && files->terminalMode) {
    if (auto error = files->terminalMode(fd, &mode)) {
      return error;
    }
  }

  *attr = {};
  attr->c_iflag = ICRNL;
  attr->c_oflag = OPOST | ONLCR;
  attr->c_cflag = B38400 | CS8 | CREAD;
  attr->c_lflag =
      (mode.canonical ? ICANON : 0) | (mode.echo ? ECHO : 0) | (mode.signals ? ISIG : 0);
  attr->c_cc[VINTR] = 3;
  attr->c_cc[VQUIT] = 28;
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
    // Answered rather than refused, as it was before there was anything to set: a program with no
    // file table has no terminal to change and nothing depending on the change.
    return 0;
  }

  desktop::base::TerminalSettings mode;
  mode.canonical = (attr->c_lflag & ICANON) != 0;
  mode.echo = (attr->c_lflag & ECHO) != 0;
  mode.signals = (attr->c_lflag & ISIG) != 0;
  mode.minimum = attr->c_cc[VMIN];
  return files->setTerminalMode(fd, &mode);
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

  // A stream that is a terminal to the C library but has no screen behind it -- a captured stream
  // in a test. Something has to be said, and a line editor dividing by a width of zero is worse
  // than one drawing to the wrong width.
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
  if (request == TIOCSPGRP) {
    *result = 0;
    return 0;
  }
  if (request == TIOCGWINSZ) {
    auto error = sysdep<Tcgetwinsize>(fd, static_cast<struct winsize *>(argument));
    if (!error) {
      *result = 0;
    }
    return error;
  }
  return ENOTTY;
}

int Sysdeps<Sigaction>::operator()(int signal, const struct sigaction *action,
                                   struct sigaction *oldAction) {
  // Recorded rather than armed. The kernel raises no signals, so what the record is for is the two
  // that something here does deliver: a terminal event, which the descriptor table in
  // library/base-cpp turns into SIGWINCH or SIGINT out of the read that returned it, and a signal
  // the program raises at itself. See <base/signal.h>.
  //
  // Everything else a program installs is accepted, and runs only where the program raises it at
  // itself -- see Kill below. Nothing else raises one, which is why the minimal zsh port rejects
  // the background and job-control constructs that would depend on one.
  if (!desktop::base::setSignalAction(signal, action, oldAction)) {
    return EINVAL;
  }

  return 0;
}

// Signals this process raises at itself, which is the whole of what kill can mean here: there is no
// way to reach another program's C library, and the kernel raises nothing of its own. raise() and
// abort() are what arrive.
//
// A recorded handler runs, on this thread and before the call returns, exactly as a terminal
// event's does. Anything else takes the default action, and the two defaults that matter are to
// ignore the signal and to end the program -- there is no core to write, and no parent to report a
// status to beyond the one exit() already carries.
int Sysdeps<Kill>::operator()(pid_t pid, int signal) {
  if (pid != sysdep<GetPid>()) {
    return ESRCH;
  }

  struct sigaction current = {};
  if (!desktop::base::setSignalAction(signal, nullptr, &current)) {
    return EINVAL;
  }

  if (desktop::base::deliverSignal(signal)) {
    return 0;
  }

  if ((current.sa_handler == SIG_IGN) || ignoredByDefault(signal)) {
    return 0;
  }

  // Straight to the port, for the reason LibcLog is: abort() is one of the callers, and the
  // allocator and the RPC stack are what an aborting program is least able to trust.
  char line[64];
  auto used = snprintf(line, sizeof(line), "Ended by signal %d.", signal);
  if (used > 0) {
    auto length =
        (static_cast<size_t>(used) < sizeof(line)) ? static_cast<size_t>(used) : sizeof(line) - 1;
    desktop::base::logToPort(desktop::base::LogLevel::kFatal, desktop::base::logTag(), line,
                             length);
  }

  sysdep<Exit>(kSignalExitBase + signal);
  return 0;
}

// Interval timers, which are the same promise the handler above makes: accepted, recorded nowhere,
// and never kept. Every one of them expires by raising a signal -- SIGALRM, SIGVTALRM or SIGPROF
// -- so a timer armed while signal delivery is missing is a timer that cannot go off, and counting
// one down would only make the silence look like a bug.
//
// It is answered rather than left out because zsh's line editor arms an alarm before every line it
// reads and disarms it afterwards, and an unimplemented sysdep logs a line on each of those calls.
// The old value is the zeroes of a timer that was never running, which is the truth here.
int Sysdeps<SetItimer>::operator()(int which, const struct itimerval *, struct itimerval *old) {
  if (which != ITIMER_REAL && which != ITIMER_VIRTUAL && which != ITIMER_PROF) {
    return EINVAL;
  }

  if (old) {
    *old = {};
  }
  return 0;
}

// The contended path of every lock mlibc has. The uncontended one is a compare and exchange that
// never reaches these; a thread arriving here has already lost that exchange and is parking on the
// word it lost it on.
int Sysdeps<FutexWait>::operator()(int *pointer, int expected, const struct timespec *time) {
  // A null deadline is a wait with no end. mlibc passes an absolute one, and the kernel counts
  // microseconds from now, so what goes across is the difference -- and a deadline already past is
  // a wait of no length rather than one of a length that wrapped.
  int64_t timeout = -1;
  if (time) {
    struct timespec now = {};
    if (clock_gettime(CLOCK_MONOTONIC, &now)) {
      return EINVAL;
    }

    timeout = ((time->tv_sec - now.tv_sec) * 1000000ll) + ((time->tv_nsec - now.tv_nsec) / 1000ll);
    if (timeout < 0) {
      timeout = 0;
    }
  }

  auto error = desktop::base::futexWait(pointer, expected, timeout);
  return (error == desktop::SystemCallError::kSuccess) ? 0 : static_cast<int>(error);
}

int Sysdeps<FutexWake>::operator()(int *pointer, bool all) {
  auto error = desktop::base::futexWake(pointer, all ? SIZE_MAX : 1);
  return (error == desktop::SystemCallError::kSuccess) ? 0 : static_cast<int>(error);
}
} // namespace mlibc

// ioctl normally belongs to mlibc's optional glibc surface, which DesktopOS does not otherwise
// build. Terminal window sizing is POSIX-facing functionality zsh uses directly, so provide the
// small public entry point beside its sysdep instead of enabling that whole option.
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
