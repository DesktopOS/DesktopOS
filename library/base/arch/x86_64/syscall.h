/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call stubs
 *   Desktop Base Library
 **********************************************************/
#pragma once

// How a call is made on this architecture, and the only part of the path that is written by hand
// on the user side. These stay inside the library: a program calls printf or desktop::base::write
// rather than a stub, so the trap mechanism and the argument registers can change without touching
// anything linked against it. Their one caller is the generated stubs.cpp, which tools/syscalls.py
// produces from common-include/base/system.
//
// The number goes in rax and the result comes back in it: the value on success, or the negation of
// an errno. Arguments take rdi, rsi, rdx, r10, r8 and r9 -- System V order with r10 standing in for
// rcx, which the syscall instruction overwrites with the return address. r11 goes the same way,
// holding the flags, so both are clobbers here. Memory is clobbered because the kernel reads and
// writes through the pointers passed to it.
//
// The overloads past four arguments have no caller yet. They are here because the register order is
// the property of the interface rather than of any one call, and an unused inline function costs
// nothing.
namespace desktop::base {

inline long systemCall(long number) {
  long result;
  __asm__ __volatile__("syscall" : "=a"(result) : "a"(number) : "rcx", "r11", "memory", "cc");
  return result;
}

inline long systemCall(long number, long first) {
  long result;
  __asm__ __volatile__("syscall"
                       : "=a"(result)
                       : "a"(number), "D"(first)
                       : "rcx", "r11", "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second) {
  long result;
  __asm__ __volatile__("syscall"
                       : "=a"(result)
                       : "a"(number), "D"(first), "S"(second)
                       : "rcx", "r11", "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second, long third) {
  long result;
  __asm__ __volatile__("syscall"
                       : "=a"(result)
                       : "a"(number), "D"(first), "S"(second), "d"(third)
                       : "rcx", "r11", "memory", "cc");
  return result;
}

// r10, r8 and r9 have no constraint letter, so from here down the arguments are placed with
// register variables and handed to the asm by name.
inline long systemCall(long number, long first, long second, long third, long fourth) {
  long result;
  register long fourthRegister __asm__("r10") = fourth;
  __asm__ __volatile__("syscall"
                       : "=a"(result)
                       : "a"(number), "D"(first), "S"(second), "d"(third), "r"(fourthRegister)
                       : "rcx", "r11", "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second, long third, long fourth, long fifth) {
  long result;
  register long fourthRegister __asm__("r10") = fourth;
  register long fifthRegister __asm__("r8") = fifth;
  __asm__ __volatile__("syscall"
                       : "=a"(result)
                       : "a"(number), "D"(first), "S"(second), "d"(third), "r"(fourthRegister),
                         "r"(fifthRegister)
                       : "rcx", "r11", "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second, long third, long fourth, long fifth,
                       long sixth) {
  long result;
  register long fourthRegister __asm__("r10") = fourth;
  register long fifthRegister __asm__("r8") = fifth;
  register long sixthRegister __asm__("r9") = sixth;
  __asm__ __volatile__("syscall"
                       : "=a"(result)
                       : "a"(number), "D"(first), "S"(second), "d"(third), "r"(fourthRegister),
                         "r"(fifthRegister), "r"(sixthRegister)
                       : "rcx", "r11", "memory", "cc");
  return result;
}
} // namespace desktop::base
