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

// Marks a declaration as a system call. Expands to nothing (the compiler sees an ordinary
// declaration); tools/syscalls.py reads it.
//
// The generator accepts a deliberately narrow form and rejects, rather than skips, anything else: a
// return type of SystemCallError (or void for a [[noreturn]] call), at most six parameters, and
// scalar or pointer parameter types, since the emitted cast depends on the type's spelling.
//
// An enumeration is a scalar, and a parameter takes the enumeration's type rather than a long. It
// crosses as its value in a register, and the kernel's thunk casts whatever the register held back
// to the type, so a handler checks that the value names an enumerator.
//
// Each header's wrappers are generated into <header>.calls.h, which the header includes at its end,
// so every type a header's calls name must be declared in it or in a header it includes.
#define SystemCall

// In desktop rather than desktop::base, like Handle: both sides of a call use it, and the generated
// kernel handlers in desktop::kernel::syscall would not find names in desktop::base.
namespace desktop {

// The result of every call. The underlying type is register-width, which also makes casting an
// unrecognized errno to this well defined.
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
