/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ELF executable loader
 *   Desktop Kernel Core Component
 **********************************************************/
#include <internal/boot.h>
#include <internal/runtime.h>
#include <private/runtime.h>

namespace desktop {

ElfExecutable::ElfExecutable(const char *name, const void *image)
    : ehdr_(reinterpret_cast<const ElfW(Ehdr) *>(image)), name_(name) {
  if ((ehdr()->e_ident[EI_MAG0] != ELFMAG0) || (ehdr()->e_ident[EI_MAG1] != ELFMAG1) ||
      (ehdr()->e_ident[EI_MAG2] != ELFMAG2) || (ehdr()->e_ident[EI_MAG3] != ELFMAG3) ||
      (ehdr()->e_ident[EI_CLASS] != kMClass) || (ehdr()->e_ident[EI_DATA] != ELFDATA2LSB) ||
      (ehdr()->e_ident[EI_VERSION] != EV_CURRENT) || (ehdr()->e_machine != kMMachine) ||
      (ehdr()->e_version != EV_CURRENT) || !ehdr()->e_phoff || !ehdr()->e_phentsize ||
      !ehdr()->e_phnum || !ehdr()->e_shnum) {
    throw InvalidFormatException();
  }
}

const ElfW(Ehdr) * ElfExecutable::ehdr() const { return ehdr_; }

const char *ElfExecutable::name() const { return name_; }

const ElfW(Phdr) * ElfExecutable::phdr(ElfW(Half) index) const {
  return reinterpret_cast<const ElfW(Phdr) *>(
      addPtr(ehdr(), ehdr()->e_phoff + ehdr()->e_phentsize * index));
}
} // namespace desktop

namespace desktop::kernel {
ElfExecutable KernelExecutable("Kernel", &__executable_start);
} // namespace desktop::kernel
