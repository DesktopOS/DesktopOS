/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   C library system dependencies
 *   Desktop Base Library
 **********************************************************/
#include <abi-bits/errno.h>
#include <abi-bits/vm-flags.h>
#include <base/memory.h>
#include <base/system/console.h>
#include <base/system/futex.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/system/time.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/allocator.hpp>
#include <string.h>
#include <tcb.h>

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
  ssize_t written;

  // Standard error, which the kernel sends to the console alongside standard output. A panic that
  // happens before the console exists is lost, and there is nowhere else for it to go from ring
  // three: the serial port is the kernel's.
  sysdep<Write>(2, message, strlen(message), &written);
  sysdep<Write>(2, "\n", 1, &written);
}

// The process and not only the calling thread. This is where the C library's exit ends up, and
// exit ends a program: a process left running with its C library shut down under it could do
// nothing useful, and returning from main is the ordinary way a program reaches here.
void Sysdeps<Exit>::operator()(int status) { desktop::base::processExit(status); }

int Sysdeps<Write>::operator()(int fd, const void *buffer, size_t size, ssize_t *written) {
  // A local rather than the caller's pointer: mlibc counts in ssize_t and the call counts in
  // size_t, and the kernel is not writing through a pointer of a width it was not given.
  size_t count = 0;
  auto result = desktop::base::write(fd, buffer, size, &count);

  if (failed(result)) {
    return errorOf(result);
  }

  *written = static_cast<ssize_t>(count);
  return 0;
}

int Sysdeps<Isatty>::operator()(int fd) {
  // Both descriptors a program can write to are the console, and the console is a terminal. The
  // answer stops being uniform when there is a descriptor table, not before.
  return ((fd == 1) || (fd == 2)) ? 0 : ENOTTY;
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

int Sysdeps<VmMap>::operator()(void *hint, size_t size, int prot, int flags, int fd, off_t offset,
                               void **window) {
  (void)offset;

  // Only the anonymous case. Mapping a file needs a descriptor table and a page cache, neither of
  // which exists; refusing is what lets mlibc fall back rather than hand back a window of zeroes
  // that a program would take for file contents.
  if (!(flags & MAP_ANONYMOUS) || (fd >= 0)) {
    return ENOSYS;
  }

  desktop::MemoryPermissions permissions;
  if (!permissionsOf(prot, permissions)) {
    return EINVAL;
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

// Everything below is declined rather than implemented. mlibc requires these to exist because a
// program can reach them from the standard headers, not because it needs them to start: returning
// ENOSYS turns each into a failed call in the program rather than a link error or a stub that
// pretends to have worked.
//
// There is no file system and no descriptor table yet, so open, read, close and seek have nothing
// to act on. Write is the exception only because the console is not reached through a descriptor.
int Sysdeps<Open>::operator()(const char *pathname, int flags, mode_t mode, int *fd) {
  (void)pathname;
  (void)flags;
  (void)mode;
  (void)fd;
  return ENOSYS;
}

int Sysdeps<Read>::operator()(int fd, void *buffer, size_t count, ssize_t *read) {
  (void)fd;
  (void)buffer;
  (void)count;
  (void)read;
  return ENOSYS;
}

int Sysdeps<Close>::operator()(int fd) {
  (void)fd;
  return ENOSYS;
}

int Sysdeps<Seek>::operator()(int fd, off_t offset, int whence, off_t *newOffset) {
  (void)fd;
  (void)offset;
  (void)whence;
  (void)newOffset;

  // ESPIPE rather than ENOSYS: the console is the only thing open, and it is not seekable. mlibc's
  // stdio asks this of every stream to decide whether it can be buffered by position.
  return ESPIPE;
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
