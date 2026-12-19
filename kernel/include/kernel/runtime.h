/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Runtime library
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <elf.h>
#include <link.h>
#include <type_traits>

namespace desktop {
// An ELF image the kernel reads program headers from: itself, and the executables it builds
// processes from. Nothing is linked at run time, so this only handles headers.
class ElfExecutable : private boost::noncopyable {
public:
  ElfExecutable(const char *name, const void *image);

  const ElfW(Ehdr) * ehdr() const;
  const char *name() const;
  const ElfW(Phdr) * phdr(ElfW(Half) index) const;

private:
  const ElfW(Ehdr) * ehdr_;
  static constexpr unsigned char kMClass = ELFCLASS64;

  // The only machine type the kernel loads images for: its own (the first instance of this class is
  // the kernel's own image). Taken from the compiler rather than architecture headers because
  // <kernel/runtime.h> is also included from user mode through the loader, where <arch/...> is not
  // available.
#if defined(__x86_64__)
  static constexpr ElfW(Half) kMMachine = EM_X86_64;
#elif defined(__aarch64__)
  static constexpr ElfW(Half) kMMachine = EM_AARCH64;
#else
#error "No ELF machine type for this architecture"
#endif

  const char *name_;
};

template <class T> T addPtr(T ptr, size_t offset) {
  return reinterpret_cast<T>(reinterpret_cast<size_t>(ptr) + offset);
}

template <typename T, std::size_t N> constexpr std::size_t countof(T const (&)[N]) { return N; }

template <class T> bool isPowerOf2(T value) { return value && !(value & (value - 1)); }

// The exponent of the smallest power of two not less than `value`. Zero for both zero and one, so
// requests for nothing and for one both get the smallest block.
template <class T> unsigned ceilLog2(T value) {
  return (value <= 1)
             ? 0
             : static_cast<unsigned>(64 - __builtin_clzll(static_cast<uint64_t>(value) - 1));
}

// Index of the lowest set bit. Undefined for zero, which every caller has already excluded.
inline unsigned lowestSetBit(uint64_t value) {
  assert(value);
  return static_cast<unsigned>(__builtin_ctzll(value));
}

// The alignment has the value's type, so that an alignment of 4 GB or more is not truncated and the
// mask built from it keeps the bits of a 64-bit value above bit 31.
template <class T> T alignDown(T value, std::type_identity_t<T> alignment) {
  assert(isPowerOf2(alignment));
  return value & ~(alignment - 1);
}

template <class T> T alignUp(T value, std::type_identity_t<T> alignment) {
  assert(isPowerOf2(alignment));
  return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace desktop

namespace desktop::kernel {
// The kernel's own image, read by the exception unwinder and symbol lookup.
extern ElfExecutable KernelExecutable;
} // namespace desktop::kernel
