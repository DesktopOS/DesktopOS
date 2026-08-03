/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call interface
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// The kernel dispatcher and every user program share this file, so it stays plain C: a program is
// freestanding and cannot include anything the rest of common-include depends on.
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

enum SystemCall {
  // Writes to the console. Arguments are a file descriptor, a buffer and a length; the result is
  // the number of bytes written. The descriptor must be 1 or 2 -- there is no descriptor table yet,
  // and both go to the same console -- and anything else is -kErrorBadFile.
  kSystemCallWrite = 1,

  // Destroys the calling thread. Takes an exit code and does not return.
  kSystemCallExit = 2,

  // Maps anonymous, zeroed, read/write memory. Arguments are a hint, which is honoured only when it
  // is zero, and a length in bytes; the result is the address of the mapping. The C library builds
  // its heap and every thread control block out of this.
  kSystemCallAllocate = 3,

  // Unmaps a range obtained from kSystemCallAllocate. Arguments are an address and a length.
  kSystemCallFree = 4,

  // Sets the calling thread's thread pointer, which on x86_64 is the base of fs. Takes the address
  // the thread control block sits at. It is read back through fs-relative addressing by every
  // thread-local access the C library makes.
  kSystemCallSetThreadPointer = 5,

  // Reads a clock. Arguments are a clock identifier and two out pointers, for whole seconds and for
  // the nanoseconds within the second.
  kSystemCallClockGet = 6
};

// Clock identifiers for kSystemCallClockGet. These match mlibc's <abi-bits/clockid_t.h> for the two
// clocks that exist; a program reaches them as CLOCK_REALTIME and CLOCK_MONOTONIC.
enum SystemCallClock { kSystemCallClockRealtime = 0, kSystemCallClockMonotonic = 1 };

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
