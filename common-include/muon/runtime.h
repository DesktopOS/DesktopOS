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

  void *m_base;
  static constexpr unsigned char kMClass = ELFCLASS64;
  const ElfW(Ehdr) * m_ehdr;
  InitFini m_fini;
  InitFini *m_finiArray;
  ElfW(Addr) m_finiArraySize;
  const uint32_t *m_hash;
  InitFini m_init;
  InitFini *m_initArray;
  ElfW(Addr) m_initArraySize;
  const ElfW(Rel) * m_jmprel;
  const ElfExecutable *m_library;
  static constexpr ElfW(Half) kMMachine = EM_X86_64;
  const char *m_name;
  uintptr_t *m_pltgot;
  ElfW(Addr) m_pltrel;
  ElfW(Addr) m_pltrelSize;
  const ElfW(Rel) * m_rel;
  const ElfW(Rela) * m_rela;
  ElfW(Addr) m_relaEnt;
  ElfW(Addr) m_relaSize;
  ElfW(Addr) m_relEnt;
  ElfW(Addr) m_relSize;
  const char *m_strtab;
  ElfW(Addr) m_strtabSize;
  ElfW(Addr) m_symEnt;
  const ElfW(Sym) * m_symtab;
};

template <class T> T addPtr(T ptr, size_t offset) {
  return reinterpret_cast<T>(reinterpret_cast<size_t>(ptr) + offset);
}

template <typename T, std::size_t N> constexpr std::size_t countof(T const (&)[N]) { return N; }

template <class T> bool isPowerOf2(T value) { return value && !(value & (value - 1)); }

template <class T> T alignDown(T value, unsigned alignment) {
  assert(isPowerOf2(alignment));
  return value & ~(alignment - 1);
}

template <class T> T alignUp(T value, unsigned alignment) {
  assert(isPowerOf2(alignment));
  return (value + alignment - 1) & -alignment;
}
} // namespace desktop
