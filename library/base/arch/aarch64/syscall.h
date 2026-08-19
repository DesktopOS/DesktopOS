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
// The number goes in x8 and the result comes back in x0: the value on success, or the negation of
// an errno. Arguments take x0 to x5, which is AAPCS64's own order -- the number is in x8 rather
// than in the first argument register for the reason Linux puts it there, that a call taking eight
// arguments and a number would not otherwise fit in the registers a call may use.
//
// AArch64 has no constraint letter for a particular register, so every one of these is placed with
// a register variable and handed to the asm by name. x0 is written as an in-out operand, being both
// the first argument and the result.
//
// Memory is clobbered because the kernel reads and writes through the pointers passed to it. The
// condition flags are declared clobbered as well, which is conservative -- a return from exception
// restores PSTATE wholesale -- and costs nothing.
//
// The overloads past four arguments have no caller yet. They are here because the register order is
// the property of the interface rather than of any one call, and an unused inline function costs
// nothing.
namespace desktop::base {

inline long systemCall(long number) {
  register long result __asm__("x0");
  register long numberRegister __asm__("x8") = number;
  __asm__ __volatile__("svc #0" : "=r"(result) : "r"(numberRegister) : "memory", "cc");
  return result;
}

inline long systemCall(long number, long first) {
  register long result __asm__("x0") = first;
  register long numberRegister __asm__("x8") = number;
  __asm__ __volatile__("svc #0" : "+r"(result) : "r"(numberRegister) : "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second) {
  register long result __asm__("x0") = first;
  register long secondRegister __asm__("x1") = second;
  register long numberRegister __asm__("x8") = number;
  __asm__ __volatile__("svc #0"
                       : "+r"(result)
                       : "r"(secondRegister), "r"(numberRegister)
                       : "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second, long third) {
  register long result __asm__("x0") = first;
  register long secondRegister __asm__("x1") = second;
  register long thirdRegister __asm__("x2") = third;
  register long numberRegister __asm__("x8") = number;
  __asm__ __volatile__("svc #0"
                       : "+r"(result)
                       : "r"(secondRegister), "r"(thirdRegister), "r"(numberRegister)
                       : "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second, long third, long fourth) {
  register long result __asm__("x0") = first;
  register long secondRegister __asm__("x1") = second;
  register long thirdRegister __asm__("x2") = third;
  register long fourthRegister __asm__("x3") = fourth;
  register long numberRegister __asm__("x8") = number;
  __asm__ __volatile__("svc #0"
                       : "+r"(result)
                       : "r"(secondRegister), "r"(thirdRegister), "r"(fourthRegister),
                         "r"(numberRegister)
                       : "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second, long third, long fourth, long fifth) {
  register long result __asm__("x0") = first;
  register long secondRegister __asm__("x1") = second;
  register long thirdRegister __asm__("x2") = third;
  register long fourthRegister __asm__("x3") = fourth;
  register long fifthRegister __asm__("x4") = fifth;
  register long numberRegister __asm__("x8") = number;
  __asm__ __volatile__("svc #0"
                       : "+r"(result)
                       : "r"(secondRegister), "r"(thirdRegister), "r"(fourthRegister),
                         "r"(fifthRegister), "r"(numberRegister)
                       : "memory", "cc");
  return result;
}

inline long systemCall(long number, long first, long second, long third, long fourth, long fifth,
                       long sixth) {
  register long result __asm__("x0") = first;
  register long secondRegister __asm__("x1") = second;
  register long thirdRegister __asm__("x2") = third;
  register long fourthRegister __asm__("x3") = fourth;
  register long fifthRegister __asm__("x4") = fifth;
  register long sixthRegister __asm__("x5") = sixth;
  register long numberRegister __asm__("x8") = number;
  __asm__ __volatile__("svc #0"
                       : "+r"(result)
                       : "r"(secondRegister), "r"(thirdRegister), "r"(fourthRegister),
                         "r"(fifthRegister), "r"(sixthRegister), "r"(numberRegister)
                       : "memory", "cc");
  return result;
}
} // namespace desktop::base
