/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call interface
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// The headers beside this one declare every system call the kernel provides, as ordinary C++
// declarations carrying the SystemCall marker below. The kernel and the base library both include
// them, and tools/syscalls.py reads them to produce the call numbers, the kernel's dispatch table
// and user mode's stubs -- so the three cannot disagree about an argument order or a cast.
//
// Only the kernel and the base library include these. Both sides declare their half in a namespace
// of its own: user mode's stubs are ordinary desktop::base functions, so a program that reaches one
// does so through a header in user-include and never learns how the trap is made, while the
// kernel's handlers are desktop::kernel::syscall and are defined in kernel/syscall.
//
// Calls are made with the syscall instruction, which is what the architecture provides for the
// purpose: it switches privilege without reading a descriptor, and sysretq returns without
// reloading one. It performs no stack switch of its own, so kernel/arch/x86_64/kernel.S builds by
// hand the frame a gate would have pushed -- from there on a call looks like any other trap.
//
// The number goes in rax, and the result comes back in rax. Arguments are passed in rdi, rsi, rdx,
// r10, r8, r9 -- the ordinary System V order except that r10 stands in for rcx, which the
// instruction overwrites with the return address. It overwrites r11 with the flags as well, so
// neither register survives a call.
//
// Every call returns SystemCallError, and a call that has something to say says it through an out
// parameter. The result register carries an error and nothing else, so there is no value a caller
// has to interpret twice and no address that could be mistaken for a failure. The values are
// errno's: the C library is mlibc, whose sysdeps hand one straight back to it, so the numbers below
// are its numbers -- see external/mlibc/abis/linux/errno.h, which is the source of truth.
// Duplicating them here is deliberate, because the mlibc headers are user space's and the kernel
// does not include them; the kernel's own errno.h is llvm-libc's generic list, which stops short of
// several of these and has libc++ supply placeholders for the rest.
//
// A handler is free to let an exception out. The generated dispatcher catches everything and turns
// it into one of these, so the kernel's ordinary way of reporting a failure reaches user mode --
// which has no unwinder and could not be handed one -- as an error code.
//
// Call numbers are not part of this file and are not stable. They are assigned by position from the
// declarations, so inserting a call renumbers the ones after it; nothing is loaded that was built
// against an older kernel, and when something is, the numbers become an input to the generator
// rather than an output.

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
  // The call did what was asked. Anything it had to report is in the out parameters by now.
  kSuccess = 0,

  // ENOENT. The object named by an argument does not exist.
  kNotFound = 2,

  // EIO. The kernel failed in a way it has no better name for. The dispatcher returns this for an
  // exception it does not recognise, which is the only thing that should ever produce it.
  kUnexpected = 5,

  // EINTR. What was being waited for did not arrive because something else had to be attended to
  // first, and the wait should be made again.
  //
  // The kernel never returns this: it is what a *service* answers a pending call with when the
  // reason to stop waiting is one the caller has to act on rather than an error -- a console
  // telling a blocked reader that the terminal has changed size. the descriptor table in
  // library/base-cpp turns it into
  // the SIGWINCH it stands for. It is not kCanceled, which says what was waited for was taken away
  // and is not coming; this says ask again.
  kInterrupted = 4,

  // ENOEXEC. Something the kernel was asked to read was malformed, or referred to a symbol that
  // could not be resolved.
  kBadFormat = 8,

  // EBADF. A handle or descriptor argument named nothing, or named an object of the wrong kind.
  kBadFile = 9,

  // EAGAIN. The operation cannot be performed yet, and can be retried.
  kNotReady = 11,

  // ENOMEM. The request could not be satisfied out of the address space or out of physical memory.
  kNoMemory = 12,

  // EFAULT. A pointer argument was outside the calling process's half of the address space, or
  // named a page that is not mapped.
  kAccess = 14,

  // EEXIST. The object the call would have created is already there.
  kExists = 17,

  // EINVAL. An argument was outside the range the call accepts, or the operation makes no sense on
  // what it was given.
  kInvalid = 22,

  // ERANGE. A request fell outside the bounds of the object it names.
  kOutOfBounds = 34,

  // EDEADLK. A lock that is not reentrant was entered reentrantly.
  kDeadlock = 35,

  // ENOSYS. No such call number, or a call that exists declining a request it does not implement
  // yet.
  kNoCall = 38,

  // ELOOP. A path walk followed symbolic links until it stopped believing there was an end to
  // them, which is the only way a walk can fail to terminate and so the only thing it counts.
  kTooManyLinks = 40,

  // ETIMEDOUT. A wait reached the time it was given without what it was waiting for arriving. It
  // is not kNotReady: that says there was nothing there when asked, and this says the asking is
  // over, which is a difference a condition variable with a deadline has to be able to see.
  kTimedOut = 110,

  // ECANCELED. What was being waited for was taken away rather than answered. It is what the last
  // packet of a binding whose handle was closed carries, which is how a waiter is told to stop
  // expecting anything more on that key.
  kCanceled = 125
};
} // namespace desktop
