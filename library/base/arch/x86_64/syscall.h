/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call stubs
 *   Desktop Base Library
 **********************************************************/
#pragma once

// x86-64 trap helpers used by the generated syscall stubs.
// rax carries the call number and returns SystemCallError. Arguments use rdi, rsi,
// rdx, r10, r8 and r9. syscall clobbers rcx and r11; the memory clobber covers
// kernel access through argument pointers.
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
