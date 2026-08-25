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
#include <base/memory.h>
#include <base/pageset.h>
#include <base/system/debug.h>
#include <base/system/futex.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/system/time.h>
#include <base/system/vmar.h>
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
  // Straight to the debug port rather than through Write and whatever a descriptor turns out to be.
  // This is mlibc talking about itself, which is a log line by every part of the definition in
  // services/output.md -- and it is reached from panics and from the allocator, where a table of
  // function pointers into the RPC stack is the last thing that should be trusted to work.
  size_t written = 0;
  desktop::base::debugWrite(message, strlen(message), &written);
  desktop::base::debugWrite("\n", 1, &written);
}

// The process and not only the calling thread. This is where the C library's exit ends up, and
// exit ends a program: a process left running with its C library shut down under it could do
// nothing useful, and returning from main is the ordinary way a program reaches here.
void Sysdeps<Exit>::operator()(int status) { desktop::base::processExit(status); }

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

int Sysdeps<Isatty>::operator()(int fd) {
  const auto *files = desktop::base::fileOperations();

  if (!files) {
    // The debug port everything falls back to is not seekable and is written a line at a time, so
    // saying it is a terminal is what gets stdio to line buffer rather than hold a program's output
    // until it exits.
    return ((fd == 1) || (fd == 2)) ? 0 : ENOTTY;
  }

  desktop::base::FileKind kind = desktop::base::FileKind::kRegular;
  uint64_t size = 0;
  auto error = files->measure(fd, nullptr, &size, &kind);

  if (error) {
    return error;
  }

  return (kind == desktop::base::FileKind::kCharacter) ? 0 : ENOTTY;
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
  // makes it writable, and a writable window onto the pageset would be a writable window onto the
  // page cache everybody else is reading.
  auto shared = (flags & MAP_PRIVATE) != 0;
  request.protection = static_cast<long>(shared ? desktop::MemoryPermissions::kRead : permissions);
  request.cacheAttributes = static_cast<long>(desktop::MemoryCache::kWriteBack);
  request.pageset = pages;
  request.pagesetOffset = static_cast<size_t>(start);

  uintptr_t placed = 0;
  if (auto error = desktop::base::vmarMap(&request, &placed); failed(error)) {
    return errorOf(error);
  }

  if (shared) {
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

// Everything below goes through the table in <base/files.h>, which whichever library provides files
// installs before a program's own code runs.
//
// It has to be a table rather than a call. Reaching a file system means a Cap'n Proto client on an
// executor, and both are linked above this library rather than in it -- so a program that links no
// file library leaves the table empty and gets the ENOSYS these used to return outright. Write is
// not among them, the console not being reached through a descriptor.
int Sysdeps<Open>::operator()(const char *pathname, int flags, mode_t mode, int *fd) {
  // Nothing is created and nothing is truncated, so the mode a caller would have created it with
  // has nothing to say. Read-only is enforced below, where the flags are looked at.
  (void)mode;

  const auto *files = desktop::base::fileOperations();
  return files ? files->open(pathname, flags, fd) : ENOSYS;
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
  (void)flags;

  const auto *files = desktop::base::fileOperations();
  if (!files) {
    return ENOSYS;
  }

  // A descriptor or a path, which is the whole of what these four targets are. The two that name
  // something relative to a descriptor need a directory descriptor, and there are none.
  auto byPath = (fsfdt == mlibc::fsfd_target::path);
  if (!byPath && (fsfdt != mlibc::fsfd_target::fd)) {
    return ENOSYS;
  }

  uint64_t size = 0;
  auto kind = desktop::base::FileKind::kRegular;
  if (auto error = files->measure(byPath ? -1 : fd, byPath ? path : nullptr, &size, &kind)) {
    return error;
  }

  // What there is to say. There are no owners, no times and no links yet, so the fields that would
  // carry them are left as zero rather than invented -- a program that reads one gets a value that
  // is obviously nothing rather than one that looks like an answer.
  *statbuf = {};

  switch (kind) {
  case desktop::base::FileKind::kDirectory:
    statbuf->st_mode = static_cast<mode_t>(S_IFDIR | 0555);
    break;

  case desktop::base::FileKind::kCharacter:
    statbuf->st_mode = static_cast<mode_t>(S_IFCHR | 0666);
    break;

  case desktop::base::FileKind::kRegular:
    statbuf->st_mode = static_cast<mode_t>(S_IFREG | 0444);
    break;
  }

  statbuf->st_size = static_cast<off_t>(size);
  statbuf->st_nlink = 1;
  statbuf->st_blksize = 0x1000;
  statbuf->st_blocks = static_cast<blkcnt_t>((size + 511) / 512);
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
