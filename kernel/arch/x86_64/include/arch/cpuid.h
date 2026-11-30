/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor identification
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>

namespace desktop::kernel {
// What CPUID returns for one leaf and subleaf on the processor running it.
struct CpuidRegisters {
  uint32_t eax;
  uint32_t ebx;
  uint32_t ecx;
  uint32_t edx;
};

inline CpuidRegisters cpuid(uint32_t leaf, uint32_t subleaf = 0) {
  CpuidRegisters registers;
  asm volatile("cpuid"
               : "=a"(registers.eax), "=b"(registers.ebx), "=c"(registers.ecx), "=d"(registers.edx)
               : "a"(leaf), "c"(subleaf));
  return registers;
}
} // namespace desktop::kernel
