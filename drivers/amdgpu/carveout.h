/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU frame buffer carve-out
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

namespace desktop::amdgpu {

// A piece of the frame buffer carve-out, as the CPU, the GPU and physical memory each address it.
// The CPU's mapping is write-combining, so stores need a fence (publish) before the GPU is told to
// read them.
struct CarveOutRange {
  volatile uint8_t *cpu = nullptr;
  uint64_t gpu = 0;
  uint64_t physical = 0;
  size_t size = 0;
};

// Stores through the write-combining mapping reach memory before the GPU is told to read it.
inline void publish() { asm volatile("sfence" ::: "memory"); }

// Writes back and invalidates the processor's cache lines over `size` bytes from `at`, for memory
// the GPU reaches without snooping. The kernel's cacheWriteback and cacheInvalidate do nothing on
// x86-64, where devices snoop; CLFLUSH needs no privilege.
inline void flushCpuCache(const volatile uint8_t *at, size_t size) {
  constexpr size_t kLine = 64;
  auto start = reinterpret_cast<uintptr_t>(at) & ~(kLine - 1);
  for (auto line = start; line < reinterpret_cast<uintptr_t>(at) + size; line += kLine) {
    asm volatile("clflush (%0)" ::"r"(line) : "memory");
  }
  asm volatile("mfence" ::: "memory");
}

inline void write32(volatile uint8_t *at, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(at) = value;
}

inline uint32_t read32(const volatile uint8_t *at) {
  return *reinterpret_cast<const volatile uint32_t *>(at);
}
} // namespace desktop::amdgpu
