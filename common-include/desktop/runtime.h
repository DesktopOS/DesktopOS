/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Runtime library
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/list.hpp>
#include <cassert>
#include <cstddef>
#include <elf.h>
#include <link.h>
#include <string>

namespace desktop {
class ElfExecutable : public boost::intrusive::list_base_hook<>, private boost::noncopyable {
public:
  ElfExecutable(const char *name, const void *image, ElfExecutable *library = nullptr);

  void *base() const;
  void base(void *base);
  const ElfW(Ehdr) * ehdr() const;
  void *getSymbolAddress(const std::string &name) const;
  void initializeModule();
  const char *name() const;
  const ElfW(Phdr) * phdr(ElfW(Half) index) const;
  void processDynamic();
  void processRelocations();
  void uninitializeModule();

private:
  typedef void (*InitFini)();
  void processRelocation(const ElfW(Rel) * rel, ElfW(Addr) type);
  void validate();

  void *base_;
  static constexpr unsigned char kMClass = ELFCLASS64;
  const ElfW(Ehdr) * ehdr_;
  InitFini fini_;
  InitFini *finiArray_;
  ElfW(Addr) finiArraySize_;
  const uint32_t *hash_;
  InitFini init_;
  InitFini *initArray_;
  ElfW(Addr) initArraySize_;
  const ElfW(Rel) * jmprel_;
  const ElfExecutable *library_;
  static constexpr ElfW(Half) kMMachine = EM_X86_64;
  const char *name_;
  uintptr_t *pltgot_;
  ElfW(Addr) pltrel_;
  ElfW(Addr) pltrelSize_;
  const ElfW(Rel) * rel_;
  const ElfW(Rela) * rela_;
  ElfW(Addr) relaEnt_;
  ElfW(Addr) relaSize_;
  ElfW(Addr) relEnt_;
  ElfW(Addr) relSize_;
  const char *strtab_;
  ElfW(Addr) strtabSize_;
  ElfW(Addr) symEnt_;
  const ElfW(Sym) * symtab_;
};

template <class T> T addPtr(T ptr, size_t offset) {
  return reinterpret_cast<T>(reinterpret_cast<size_t>(ptr) + offset);
}

template <typename T, std::size_t N> constexpr std::size_t countof(T const (&)[N]) { return N; }

template <class T> bool isPowerOf2(T value) { return value && !(value & (value - 1)); }

//
// The mask is widened to T before it is applied. Built from `alignment` alone it would be an
// unsigned int, and masking a 64-bit value with it silently discards everything above bit 31 --
// alignUp(0x7ffffffff000, 0x1000) came back as 0xfffff000. Every caller happened to pass a value
// below 4 GB until user stacks turned up at the top of the lower half.
//
template <class T> T alignDown(T value, unsigned alignment) {
  assert(isPowerOf2(alignment));
  return value & ~static_cast<T>(alignment - 1);
}

template <class T> T alignUp(T value, unsigned alignment) {
  assert(isPowerOf2(alignment));
  return (value + alignment - 1) & ~static_cast<T>(alignment - 1);
}
} // namespace desktop
