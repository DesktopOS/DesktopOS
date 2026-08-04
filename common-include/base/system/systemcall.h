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
// Calls are made with int 0x80 through a descriptor privilege level 3 trap gate. Entering through a
// gate rather than with the syscall instruction is what keeps the whole thing this small: the
// processor performs the stack and privilege change itself, and the trap frame the existing
// exception path already builds is exactly the register state a call needs.
//
// The number goes in rax, and the result comes back in rax. Arguments are passed in rdi, rsi, rdx,
// r10, r8, r9 -- the ordinary System V order except that r10 stands in for rcx. The substitution
// will matter if this ever moves to the syscall instruction, which clobbers rcx and r11.
//
// A call that fails returns the negation of an errno value. The C library is mlibc, whose sysdeps
// hand the magnitude straight back to it, so the numbers below are its numbers -- see
// external/mlibc/abis/linux/errno.h, which is the source of truth. Only the few the kernel itself
// returns are named here; duplicating five constants is deliberate, because the mlibc headers are
// user space's and the kernel does not include them.
//
// Call numbers are not part of this file and are not stable. They are assigned by position from the
// declarations, so inserting a call renumbers the ones after it; nothing is loaded that was built
// against an older kernel, and when something is, the numbers become an input to the generator
// rather than an output.

// Marks a declaration as a system call. It expands to nothing -- the compiler is meant to see an
// ordinary declaration -- and its reader is tools/syscalls.py.
//
// The generator accepts a deliberately narrow shape and refuses anything else rather than skipping
// it: a return type of long, or void for a call marked [[noreturn]]; at most six parameters; and
// scalar or pointer parameter types, since the cast it emits is chosen from the spelling of the
// type.
#define SystemCall

// The negation of one of these is what a failing call returns.
enum SystemCallError {
  // A file descriptor argument named nothing this call can write to.
  kSystemCallErrorBadFile = 9,

  // The request could not be satisfied out of the address space or out of physical memory.
  kSystemCallErrorNoMemory = 12,

  // A pointer argument was outside the calling process's half of the address space, or named a page
  // that is not mapped.
  kSystemCallErrorAccess = 14,

  // An argument was outside the range the call accepts.
  kSystemCallErrorInvalid = 22,

  // No such call number, or a call that exists declining a request it does not implement yet.
  kSystemCallErrorNoCall = 38
};
