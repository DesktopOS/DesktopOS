/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System call stubs
 *   Desktop Base Library
 **********************************************************/
#pragma once

// Architecture-private syscall stubs used by generated stubs.cpp.
// x8 carries the number, x0-x5 arguments, and x0 the SystemCallError result.
// Register variables select fixed AArch64 registers; x0 is an in/out operand.
// The memory clobber covers kernel access through user pointers. The condition-code
// clobber is conservative because exception return restores PSTATE.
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
