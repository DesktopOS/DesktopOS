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
#include <cstdint>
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

  // The one machine this kernel will load an image for, which is the one it is itself built for --
  // the first thing constructed with this class is the kernel's own image. Taken from the compiler
  // rather than from the architecture headers because <kernel/runtime.h> is reached from user mode
  // through the loader as well, where there is no <arch/...> on the path.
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

// The exponent of the smallest power of two that is not less than `value`. Zero for zero and for
// one alike, so that a request for nothing and a request for one both name the smallest block an
// allocator has.
template <class T> unsigned ceilLog2(T value) {
  return (value <= 1)
             ? 0
             : static_cast<unsigned>(64 - __builtin_clzll(static_cast<uint64_t>(value) - 1));
}

// Which bit of a word is the lowest one set. Undefined for zero, which every caller has already
// ruled out by asking whether there was anything set at all.
inline unsigned lowestSetBit(uint64_t value) {
  assert(value);
  return static_cast<unsigned>(__builtin_ctzll(value));
}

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
