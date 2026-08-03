/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call interface
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

//
// The kernel dispatcher and every user program share this file, so it stays plain C: a program is
// freestanding and cannot include anything the rest of common-include depends on.
//
// Calls are made with int 0x80 through a descriptor privilege level 3 trap gate. Entering through a
// gate rather than with the syscall instruction is what keeps the whole thing this small: the
// processor performs the stack and privilege change itself, and the trap frame the existing
// exception path already builds is exactly the register state a call needs.
//
// The number goes in rax, and the result comes back in rax. Arguments are passed in rdi, rsi, rdx,
// r10, r8, r9 -- the ordinary System V order except that r10 stands in for rcx. Nothing needs a
// fourth argument yet, but the substitution is free now and will matter if this ever moves to the
// syscall instruction, which clobbers rcx and r11.
//

enum SystemCall {
  //
  // Writes to the console. Arguments are a buffer and a length; the result is the number of bytes
  // written, or a negative SystemCallError.
  //
  kSystemCallWrite = 1,

  //
  // Destroys the calling thread. Takes an exit code and does not return.
  //
  kSystemCallExit = 2
};

enum SystemCallError {
  //
  // A pointer argument was outside the calling process's half of the address space, or named a page
  // that is not mapped.
  //
  kSystemCallErrorAccess = -1,

  //
  // No such call number.
  //
  kSystemCallErrorNoCall = -2
};
