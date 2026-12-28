/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
//
// A call that fills an array takes its size through an in/out count: the capacity on entry, the
// number of elements written on return. Two kinds differ in what a short array means:
// - A result that is only useful whole (channelRead's message, systemCommandLine's string) is not
//   written at all into an array too small for it. The call returns kBufferTooSmall with the count
//   set to the size needed, so a capacity of zero asks only for that.
// - A list or a stream (portWait, processList, threadList, systemProcessorInfo, systemRegionInfo,
//   debugLogRead) is written as far as it fits, and the caller asks again for the rest. A capacity
//   above the call's batch limit is taken as the limit.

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

// A system call the base library answers itself where it can, without trapping: the generated stub
// is __desktop_trap_<name>, and the library defines the exported __desktop_<name> by hand, which
// traps through that stub only where it must. Otherwise as SystemCall.
#define LibrarySystemCall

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

  // EAGAIN: the call would have to wait, and does not: a channel with nothing queued or no room, a
  // full port, a futex word that no longer holds the value, a process still running. Retrying
  // later may succeed. A wait whose deadline passes is kTimedOut instead.
  kNotReady = 11,

  // ENOMEM: insufficient memory or address space.
  kNoMemory = 12,

  // EACCES: the handle lacks a right the call needs, or the caller lacks a privilege, such as a
  // System right or a range of memory it may not wrap.
  kAccessDenied = 13,

  // EFAULT: a pointer argument names memory the caller cannot read or write.
  kFault = 14,

  // EBUSY: the operation is already under way and cannot be started again until it finishes.
  kBusy = 16,

  // EEXIST: object already exists.
  kExists = 17,

  // EINVAL: invalid argument or operation.
  kInvalid = 22,

  // EPIPE: the other end of a channel or event pair is gone. A channel's queued messages can still
  // be read; this is the answer once they have been.
  kPeerClosed = 32,

  // ERANGE: request exceeds object bounds.
  kOutOfBounds = 34,

  // EDEADLK: recursive acquisition of a nonrecursive lock.
  kDeadlock = 35,

  // ENOSYS: unsupported syscall or operation.
  kNoCall = 38,

  // ELOOP: symlink traversal limit reached.
  kTooManyLinks = 40,

  // EILSEQ: text that is not well-formed UTF-8, the system's one encoding, where it must be: a name
  // being created or renamed to. See library/text.md.
  kIllegalSequence = 84,

  // EOVERFLOW: the result does not fit the buffer the caller gave, and nothing was taken. The
  // count the caller passed now holds the size needed.
  kBufferTooSmall = 75,

  // EREMOTE: only the person at the computer can answer what the call would ask, or see what it
  // would show, and the caller is in a remote session (library/loader.md#remote-sessions).
  kRemote = 66,

  // EALREADY: what the call would undo has already happened: a binding's packet is already on its
  // way, a timer has no deadline left to cancel, a pageset was already detached.
  kAlready = 114,

  // ETIMEDOUT: wait deadline expired.
  kTimedOut = 110,

  // ECANCELED: operation or wait registration canceled.
  kCanceled = 125
};
} // namespace desktop
