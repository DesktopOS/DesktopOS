/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   C library system dependencies
 *   Desktop Base Library
 **********************************************************/
#include <abi-bits/errno.h>
#include <abi-bits/vm-flags.h>
#include <bits/ensure.h>
#include <mlibc/all-sysdeps.hpp>
#include <string.h>
#include <syscall.h>

// The bottom of mlibc. Every one of these is reached through mlibc::sysdep<Tag>, and each returns
// zero or a positive errno -- never setting errno itself, which mlibc does from the value returned.
// Results come back through out parameters.
//
// The system calls underneath return the negation of the same errno values, so the translation in
// each case is a sign change and nothing more. That is the whole reason common-include/desktop/
// syscall.h returns -errno rather than codes of its own.
namespace {

// The kernel's convention: negative is an error, anything else is the result.
bool failed(long result) { return result < 0; }

int errorOf(long result) { return static_cast<int>(-result); }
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

void Sysdeps<Exit>::operator()(int status) {
  desktop::base::systemCall(kSystemCallExit, status);
  __builtin_unreachable();
}

int Sysdeps<Write>::operator()(int fd, const void *buffer, size_t size, ssize_t *written) {
  auto result = desktop::base::systemCall(kSystemCallWrite, fd, reinterpret_cast<long>(buffer),
                                          static_cast<long>(size));

  if (failed(result)) {
    return errorOf(result);
  }

  *written = static_cast<ssize_t>(result);
  return 0;
}

int Sysdeps<Isatty>::operator()(int fd) {
  // Both descriptors a program can write to are the console, and the console is a terminal. The
  // answer stops being uniform when there is a descriptor table, not before.
  return ((fd == 1) || (fd == 2)) ? 0 : ENOTTY;
}

int Sysdeps<TcbSet>::operator()(void *pointer) {
  // x86_64 is thread local storage variant II: the thread pointer is the address of the thread
  // control block itself, and the thread local blocks sit below it. Ports on variant I
  // architectures add sizeof(Tcb) here; doing that on x86_64 would put %fs:0 past the self pointer
  // and every thread local access one block out.
  auto result =
      desktop::base::systemCall(kSystemCallSetThreadPointer, reinterpret_cast<long>(pointer));

  return failed(result) ? errorOf(result) : 0;
}

int Sysdeps<AnonAllocate>::operator()(size_t size, void **pointer) {
  auto result = desktop::base::systemCall(kSystemCallAllocate, 0, static_cast<long>(size));
  if (failed(result)) {
    return errorOf(result);
  }

  // The kernel backs the range with freshly zeroed pages, which mlibc requires: the thread control
  // block, the dynamic thread vector and the .tbss part of thread local storage are all allocated
  // through here and are never written before they are read.
  *pointer = reinterpret_cast<void *>(result);
  return 0;
}

int Sysdeps<AnonFree>::operator()(void *pointer, size_t size) {
  auto result = desktop::base::systemCall(kSystemCallFree, reinterpret_cast<long>(pointer),
                                          static_cast<long>(size));

  return failed(result) ? errorOf(result) : 0;
}

int Sysdeps<VmMap>::operator()(void *hint, size_t size, int prot, int flags, int fd, off_t offset,
                               void **window) {
  (void)prot;
  (void)offset;

  // Only the anonymous case. Mapping a file needs a descriptor table and a page cache, neither of
  // which exists; refusing is what lets mlibc fall back rather than hand back a window of zeroes
  // that a program would take for file contents.
  if (!(flags & MAP_ANONYMOUS) || (fd >= 0)) {
    return ENOSYS;
  }

  auto result = desktop::base::systemCall(kSystemCallAllocate, reinterpret_cast<long>(hint),
                                          static_cast<long>(size));

  if (failed(result)) {
    return errorOf(result);
  }

  *window = reinterpret_cast<void *>(result);
  return 0;
}

int Sysdeps<VmUnmap>::operator()(void *pointer, size_t size) {
  auto result = desktop::base::systemCall(kSystemCallFree, reinterpret_cast<long>(pointer),
                                          static_cast<long>(size));

  return failed(result) ? errorOf(result) : 0;
}

int Sysdeps<ClockGet>::operator()(int clock, time_t *secs, long *nanos) {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;

  auto result =
      desktop::base::systemCall(kSystemCallClockGet, clock, reinterpret_cast<long>(&seconds),
                                reinterpret_cast<long>(&nanoseconds));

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

// A process has one thread, so nothing ever contends a lock. mlibc's uncontended path is a compare
// and exchange that never reaches these; a build that did reach them would be one that had grown
// threads without growing a way to block on them, and ENOSYS says so rather than spinning.
int Sysdeps<FutexWait>::operator()(int *pointer, int expected, const struct timespec *time) {
  (void)pointer;
  (void)expected;
  (void)time;
  return ENOSYS;
}

int Sysdeps<FutexWake>::operator()(int *pointer, bool all) {
  (void)pointer;
  (void)all;
  return ENOSYS;
}
} // namespace mlibc
