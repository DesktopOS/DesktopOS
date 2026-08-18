#pragma once

#include <common/ptr.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::kernel::mm {

using physaddr_t = uint64_t;
constexpr uintptr_t physicalMap = 0xffffff8000000000;
constexpr size_t kPageSize = 0x1000;
extern "C" const void *__kernel_va_start;

enum class Cache {
  kNormal,
  kNoncached,
  kDevice,
};

enum class Permission {
  kNoAccess,
  kRead,
  kReadWrite,
  kReadExecute,
  kReadWriteExecute,
};

template <class T> bool isPageAligned(T address) {
  return (reinterpret_cast<uintptr_t>(address) % kPageSize) == 0;
}

template <class T> T pageAlign(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             ~static_cast<uintptr_t>(kPageSize - 1));
}

template <class T> T pageOffset(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             static_cast<uintptr_t>(kPageSize - 1));
}

template <class T> size_t pagesInSpan(T address, size_t size) {
  return ((reinterpret_cast<uintptr_t>(address) & (kPageSize - 1)) + size + kPageSize - 1) /
         kPageSize;
}

inline void *physicalAddressToVirtual(physaddr_t address) {
  return reinterpret_cast<void *>(physicalMap + address);
}

} // namespace desktop::kernel::mm