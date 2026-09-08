/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call interface
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// SystemCall declarations are inputs to tools/syscalls.py, which generates call numbers,
// dispatch thunks, exported C entry points and user-space wrappers. Kernel handlers live in
// desktop::kernel::syscall; callers use desktop::base wrappers.
//
// Architecture-private stubs define register and trap conventions. Every call returns a
// SystemCallError; values are returned through out parameters. Error numbers match mlibc's
// Linux ABI errno values, repeated here because kernel and user-space libc headers differ.
//
// The dispatcher translates exceptions into error codes; exceptions never cross the syscall
// boundary. Call numbers follow declaration order and are not stable across kernel builds.

// Marks a declaration as a system call. It expands to nothing -- the compiler is meant to see an
// ordinary declaration -- and its reader is tools/syscalls.py.
//
// The generator accepts a deliberately narrow shape and refuses anything else rather than skipping
// it: a return type of SystemCallError, or void for a call marked [[noreturn]]; at most six
// parameters; and scalar or pointer parameter types, since the cast it emits is chosen from the
// spelling of the type.
#define SystemCall

// Namespace desktop rather than desktop::base, for the reason Handle is: both sides of a call name
// this type, and the generated kernel handlers sit in desktop::kernel::syscall, which does not nest
// inside desktop::base and so would not find a name declared there.
namespace desktop {

// What every call returns. The underlying type is the width of the register it travels in, which is
// also what makes the cast of an unrecognised errno into one of these well defined.
enum class SystemCallError : long {
  // Success; results are in out parameters.
  kSuccess = 0,

  // ENOENT: named object not found.
  kNotFound = 2,

  // EIO: unexpected failure, including unrecognized handler exceptions.
  kUnexpected = 5,

  // EINTR: interrupted operation. Terminal read events are translated to this by libc.
  kInterrupted = 4,

  // ENOEXEC: malformed image/data or unresolved symbol.
  kBadFormat = 8,

  // EBADF: invalid handle/descriptor or wrong object kind.
  kBadFile = 9,

  // EAGAIN: operation cannot complete now; retry may succeed.
  kNotReady = 11,

  // ENOMEM: insufficient memory or address space.
  kNoMemory = 12,

  // EFAULT: invalid memory access or insufficient handle rights.
  kAccess = 14,

  // EEXIST: object already exists.
  kExists = 17,

  // EINVAL: invalid argument or operation.
  kInvalid = 22,

  // ERANGE: request exceeds object bounds.
  kOutOfBounds = 34,

  // EDEADLK: recursive acquisition of a nonrecursive lock.
  kDeadlock = 35,

  // ENOSYS: unsupported syscall or operation.
  kNoCall = 38,

  // ELOOP: symlink traversal limit reached.
  kTooManyLinks = 40,

  // ETIMEDOUT: wait deadline expired.
  kTimedOut = 110,

  // ECANCELED: operation or wait registration canceled.
  kCanceled = 125
};
} // namespace desktop
