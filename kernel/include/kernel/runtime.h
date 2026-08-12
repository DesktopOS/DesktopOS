/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Runtime library
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <cassert>
#include <cstddef>
#include <elf.h>
#include <link.h>

namespace desktop {
// An image the kernel reads program headers out of: itself, and the executables it builds
// processes from. Nothing is linked at run time, so this stops at the headers.
class ElfExecutable : private boost::noncopyable {
public:
  ElfExecutable(const char *name, const void *image);

  const ElfW(Ehdr) * ehdr() const;
  const char *name() const;
  const ElfW(Phdr) * phdr(ElfW(Half) index) const;

private:
  const ElfW(Ehdr) * ehdr_;
  static constexpr unsigned char kMClass = ELFCLASS64;
  static constexpr ElfW(Half) kMMachine = EM_X86_64;
  const char *name_;
};

template <class T> T addPtr(T ptr, size_t offset) {
  return reinterpret_cast<T>(reinterpret_cast<size_t>(ptr) + offset);
}

template <typename T, std::size_t N> constexpr std::size_t countof(T const (&)[N]) { return N; }

template <class T> bool isPowerOf2(T value) { return value && !(value & (value - 1)); }

// The mask is widened to T before it is applied. Built from `alignment` alone it would be an
// unsigned int, and masking a 64-bit value with it silently discards everything above bit 31 --
// alignUp(0x7ffffffff000, 0x1000) came back as 0xfffff000. Every caller happened to pass a value
// below 4 GB until user stacks turned up at the top of the lower half.
template <class T> T alignDown(T value, unsigned alignment) {
  assert(isPowerOf2(alignment));
  return value & ~static_cast<T>(alignment - 1);
}

template <class T> T alignUp(T value, unsigned alignment) {
  assert(isPowerOf2(alignment));
  return (value + alignment - 1) & ~static_cast<T>(alignment - 1);
}
} // namespace desktop

namespace desktop::kernel {
// The kernel's own image, which the exception unwinder and the symbol lookup read headers out of.
extern ElfExecutable KernelExecutable;
} // namespace desktop::kernel
