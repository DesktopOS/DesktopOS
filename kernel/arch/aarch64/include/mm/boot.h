#pragma once

#include <mm/types.h>

namespace desktop::kernel::mm::boot {

template <class T> physaddr_t kernelImageVaToPhysical(T address) {
  const auto addr = reinterpret_cast<uintptr_t>(address);
  const auto start = reinterpret_cast<uintptr_t>(&__kernel_va_start);
  assert(addr >= start);
  return addr - start;
}

void markRangeFree(physaddr_t start, physaddr_t end);
void pageDbInit(physaddr_t highest);
void pagingInit();

} // namespace desktop::kernel::mm::boot