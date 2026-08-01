/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ELF executable loader
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/runtime.h>

namespace desktop {

ElfExecutable::ElfExecutable(const char *name, const void *image, ElfExecutable *library)
    : base_(nullptr), ehdr_(reinterpret_cast<const ElfW(Ehdr) *>(image)), fini_(nullptr),
      finiArray_(nullptr), finiArraySize_(0), hash_(nullptr), init_(nullptr), initArray_(nullptr),
      initArraySize_(0), jmprel_(nullptr), library_(library), name_(name), pltgot_(nullptr),
      pltrel_(0), pltrelSize_(0), rel_(nullptr), rela_(nullptr), relaEnt_(0), relaSize_(0),
      relEnt_(0), relSize_(0), strtab_(nullptr), strtabSize_(0), symEnt_(0), symtab_(nullptr) {
  if ((ehdr()->e_ident[EI_MAG0] != ELFMAG0) || (ehdr()->e_ident[EI_MAG1] != ELFMAG1) ||
      (ehdr()->e_ident[EI_MAG2] != ELFMAG2) || (ehdr()->e_ident[EI_MAG3] != ELFMAG3) ||
      (ehdr()->e_ident[EI_CLASS] != kMClass) || (ehdr()->e_ident[EI_DATA] != ELFDATA2LSB) ||
      (ehdr()->e_ident[EI_VERSION] != EV_CURRENT) || (ehdr()->e_machine != kMMachine) ||
      (ehdr()->e_version != EV_CURRENT) || !ehdr()->e_phoff || !ehdr()->e_phentsize ||
      !ehdr()->e_phnum || !ehdr()->e_shnum) {
    throw InvalidFormatException();
  }
}

void *ElfExecutable::base() const { return base_; }

void ElfExecutable::base(void *base) {
  base_ = base;
  ehdr_ = reinterpret_cast<const ElfW(Ehdr) *>(base);
}

const ElfW(Ehdr) * ElfExecutable::ehdr() const { return ehdr_; }

void *ElfExecutable::getSymbolAddress(const std::string &name) const {
  auto s = reinterpret_cast<const unsigned char *>(name.c_str());
  uint32_t h1 = 5381;
  for (auto c = *s; c != '\0'; c = *++s) {
    h1 = h1 * 33 + c;
  }

  uint32_t numBitmasks = hash_[2];
  auto bitmasks = reinterpret_cast<const uintptr_t *>(&hash_[4]);
  uint32_t c = sizeof(uintptr_t) * 8;
  auto bitmask_word = bitmasks[(h1 / c) & (numBitmasks - 1)];
  auto hashbit1 = h1 & (c - 1);
  auto hashbit2 = ((h1 >> hash_[3]) & (c - 1));
  if (!((bitmask_word >> hashbit1) & (bitmask_word >> hashbit2) & 1)) {
    DbgPrintf("Missing symbol: '%s'", name.c_str());
    throw UnresolvedSymbolException();
  }

  auto buckets = reinterpret_cast<const uint32_t *>(&bitmasks[numBitmasks]);
  uint32_t numBuckets = hash_[0];
  auto n = buckets[h1 % numBuckets];
  if (n == 0) {
    DbgPrintf("Missing symbol: '%s'", name.c_str());
    throw UnresolvedSymbolException();
  }

  auto sym = addPtr(symtab_, n * symEnt_);
  auto hashvals = &buckets[numBuckets];
  auto hashval = &hashvals[n - hash_[1]];
  for (h1 &= ~1;; sym = addPtr(sym, symEnt_)) {
    auto h2 = *hashval++;
    if ((h1 == (h2 & ~1)) && !strcmp(name.c_str(), strtab_ + sym->st_name)) {
      if (ehdr()->e_type == ET_EXEC) {
        return reinterpret_cast<void *>(sym->st_value);
      } else {
        return addPtr(base_, sym->st_value);
      }
    }

    if (h2 & 1) {
      DbgPrintf("Missing symbol: '%s'", name.c_str());
      throw UnresolvedSymbolException();
    }
  }
}

void ElfExecutable::initializeModule() {
  if (init_) {
    init_();
  }
}

const char *ElfExecutable::name() const { return name_; }

const ElfW(Phdr) * ElfExecutable::phdr(ElfW(Half) index) const {
  return reinterpret_cast<const ElfW(Phdr) *>(
      addPtr(ehdr(), ehdr()->e_phoff + ehdr()->e_phentsize * index));
}

void ElfExecutable::processDynamic() {
  const ElfW(Dyn) *dynamic = nullptr;
  for (ElfW(Half) i = 0; i < ehdr()->e_phnum; ++i) {
    auto header = phdr(i);
    if (header->p_type == PT_DYNAMIC) {
      dynamic = reinterpret_cast<ElfW(Dyn) *>(addPtr(base_, header->p_vaddr));
      break;
    }
  }

  if (!dynamic) {
    throw InvalidFormatException();
  }

  for (; dynamic->d_tag != DT_NULL; ++dynamic) {
    switch (dynamic->d_tag) {
    case DT_PLTRELSZ:
      pltrelSize_ = dynamic->d_un.d_val;
      break;

    case DT_PLTGOT:
      pltgot_ = reinterpret_cast<uintptr_t *>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_STRTAB:
      strtab_ = reinterpret_cast<char *>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_SYMTAB:
      symtab_ = reinterpret_cast<ElfW(Sym) *>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_RELA:
      rela_ = reinterpret_cast<ElfW(Rela) *>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_RELAENT:
      relaEnt_ = dynamic->d_un.d_val;
      break;

    case DT_RELASZ:
      relaSize_ = dynamic->d_un.d_val;
      break;

    case DT_STRSZ:
      strtabSize_ = dynamic->d_un.d_val;
      break;

    case DT_SYMENT:
      symEnt_ = dynamic->d_un.d_val;
      break;

    case DT_INIT:
      init_ = reinterpret_cast<InitFini>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_FINI:
      fini_ = reinterpret_cast<InitFini>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_PLTREL:
      pltrel_ = dynamic->d_un.d_val;
      break;

    case DT_JMPREL:
      jmprel_ = reinterpret_cast<ElfW(Rel) *>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_INIT_ARRAY:
      initArray_ = reinterpret_cast<InitFini *>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_FINI_ARRAY:
      finiArray_ = reinterpret_cast<InitFini *>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_INIT_ARRAYSZ:
      initArraySize_ = dynamic->d_un.d_val;
      break;

    case DT_FINI_ARRAYSZ:
      finiArraySize_ = dynamic->d_un.d_val;
      break;

    case DT_GNU_HASH:
      hash_ = reinterpret_cast<uint32_t *>(addPtr(base_, dynamic->d_un.d_ptr));
      break;

    case DT_NEEDED:
    case DT_DEBUG:
    case DT_RELACOUNT:
      //
      // Purposely ignored.
      //
      break;

    default:
      DbgPrintf("Unknown dynamic tag %ld", dynamic->d_tag);
    }
  }

  if (!hash_ || !strtab_ || !symtab_ || !strtabSize_ || !symEnt_) {
    throw InvalidFormatException();
  }

  if (jmprel_ && (!pltrelSize_ || ((pltrel_ != DT_REL) && (pltrel_ != DT_RELA)))) {
    throw InvalidFormatException();
  }

  if (rela_ && (!relaEnt_ || !relaSize_)) {
    throw InvalidFormatException();
  }
}

void ElfExecutable::processRelocation(const ElfW(Rel) * rel, ElfW(Addr) type) {
  auto entry = reinterpret_cast<void **>(addPtr(base_, rel->r_offset));
  void *address;

  if (ELF64_R_TYPE(rel->r_info) != R_X86_64_RELATIVE) {
    auto offset = ELF64_R_SYM(rel->r_info) * symEnt_;
    auto symbol = addPtr(symtab_, offset);
    if (symbol->st_shndx == STN_UNDEF) {
      try {
        address = library_->getSymbolAddress(strtab_ + symbol->st_name);
      } catch (UnresolvedSymbolException) {
        //
        // Weak symbols may remain unbound.
        //
        if (ELF64_ST_BIND(symbol->st_info) == STB_WEAK) {
          address = nullptr;
        } else {
          throw;
        }
      }
    } else {
      address = addPtr(base_, symbol->st_value);
    }
  }

  switch (ELF64_R_TYPE(rel->r_info)) {
  case REL_SYMBOLIC:
  case REL_GOT:
  case REL_PLT:
    *entry = address;
    break;

  case REL_RELATIVE:
    *entry = base_;
    break;

  default:
    DbgPrintf("Unknown relocation offset=%p, info=%lx", rel->r_offset, rel->r_info);
  }

  if (type == DT_RELA) {
    auto rela = reinterpret_cast<const ElfW(Rela) *>(rel);
    *entry = addPtr(*entry, rela->r_addend);
  }
}

void ElfExecutable::processRelocations() {
  if (!relEnt_) {
    relEnt_ = sizeof(ElfW(Rel));
  }

  for (size_t i = 0; i < relSize_; i += relEnt_) {
    processRelocation(addPtr(rel_, i), DT_REL);
  }

  if (!relaEnt_) {
    relaEnt_ = sizeof(ElfW(Rela));
  }

  for (size_t i = 0; i < relaSize_; i += relaEnt_) {
    processRelocation(reinterpret_cast<const ElfW(Rel) *>(addPtr(rela_, i)), DT_RELA);
  }

  for (size_t i = 0; i < pltrelSize_; i += (pltrel_ == DT_REL ? relEnt_ : relaEnt_)) {
    processRelocation(addPtr(jmprel_, i), pltrel_);
  }
}

void ElfExecutable::uninitializeModule() {
  if (fini_) {
    fini_();
  }
}
} // namespace desktop
