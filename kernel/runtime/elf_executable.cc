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
    : m_base(nullptr), m_ehdr(reinterpret_cast<const ElfW(Ehdr) *>(image)), m_fini(nullptr),
      m_finiArray(nullptr), m_finiArraySize(0), m_hash(nullptr), m_init(nullptr),
      m_initArray(nullptr), m_initArraySize(0), m_jmprel(nullptr), m_library(library), m_name(name),
      m_pltgot(nullptr), m_pltrel(0), m_pltrelSize(0), m_rel(nullptr), m_rela(nullptr),
      m_relaEnt(0), m_relaSize(0), m_relEnt(0), m_relSize(0), m_strtab(nullptr), m_strtabSize(0),
      m_symEnt(0), m_symtab(nullptr) {
  if ((ehdr()->e_ident[EI_MAG0] != ELFMAG0) || (ehdr()->e_ident[EI_MAG1] != ELFMAG1) ||
      (ehdr()->e_ident[EI_MAG2] != ELFMAG2) || (ehdr()->e_ident[EI_MAG3] != ELFMAG3) ||
      (ehdr()->e_ident[EI_CLASS] != kMClass) || (ehdr()->e_ident[EI_DATA] != ELFDATA2LSB) ||
      (ehdr()->e_ident[EI_VERSION] != EV_CURRENT) || (ehdr()->e_machine != kMMachine) ||
      (ehdr()->e_version != EV_CURRENT) || !ehdr()->e_phoff || !ehdr()->e_phentsize ||
      !ehdr()->e_phnum || !ehdr()->e_shnum) {
    throw InvalidFormatException();
  }
}

void *ElfExecutable::base() const { return m_base; }

void ElfExecutable::base(void *base) {
  m_base = base;
  m_ehdr = reinterpret_cast<const ElfW(Ehdr) *>(base);
}

const ElfW(Ehdr) * ElfExecutable::ehdr() const { return m_ehdr; }

void *ElfExecutable::getSymbolAddress(const std::string &name) const {
  auto s = reinterpret_cast<const unsigned char *>(name.c_str());
  uint32_t h1 = 5381;
  for (auto c = *s; c != '\0'; c = *++s) {
    h1 = h1 * 33 + c;
  }

  uint32_t numBitmasks = m_hash[2];
  auto bitmasks = reinterpret_cast<const uintptr_t *>(&m_hash[4]);
  uint32_t c = sizeof(uintptr_t) * 8;
  auto bitmask_word = bitmasks[(h1 / c) & (numBitmasks - 1)];
  auto hashbit1 = h1 & (c - 1);
  auto hashbit2 = ((h1 >> m_hash[3]) & (c - 1));
  if (!((bitmask_word >> hashbit1) & (bitmask_word >> hashbit2) & 1)) {
    DbgPrintf("Missing symbol: '%s'", name.c_str());
    throw UnresolvedSymbolException();
  }

  auto buckets = reinterpret_cast<const uint32_t *>(&bitmasks[numBitmasks]);
  uint32_t numBuckets = m_hash[0];
  auto n = buckets[h1 % numBuckets];
  if (n == 0) {
    DbgPrintf("Missing symbol: '%s'", name.c_str());
    throw UnresolvedSymbolException();
  }

  auto sym = addPtr(m_symtab, n * m_symEnt);
  auto hashvals = &buckets[numBuckets];
  auto hashval = &hashvals[n - m_hash[1]];
  for (h1 &= ~1;; sym = addPtr(sym, m_symEnt)) {
    auto h2 = *hashval++;
    if ((h1 == (h2 & ~1)) && !strcmp(name.c_str(), m_strtab + sym->st_name)) {
      if (ehdr()->e_type == ET_EXEC) {
        return reinterpret_cast<void *>(sym->st_value);
      } else {
        return addPtr(m_base, sym->st_value);
      }
    }

    if (h2 & 1) {
      DbgPrintf("Missing symbol: '%s'", name.c_str());
      throw UnresolvedSymbolException();
    }
  }
}

void ElfExecutable::initializeModule() {
  if (m_init) {
    m_init();
  }
}

const char *ElfExecutable::name() const { return m_name; }

const ElfW(Phdr) * ElfExecutable::phdr(ElfW(Half) index) const {
  return reinterpret_cast<const ElfW(Phdr) *>(
      addPtr(ehdr(), ehdr()->e_phoff + ehdr()->e_phentsize * index));
}

void ElfExecutable::processDynamic() {
  const ElfW(Dyn) *dynamic = nullptr;
  for (ElfW(Half) i = 0; i < ehdr()->e_phnum; ++i) {
    auto header = phdr(i);
    if (header->p_type == PT_DYNAMIC) {
      dynamic = reinterpret_cast<ElfW(Dyn) *>(addPtr(m_base, header->p_vaddr));
      break;
    }
  }

  if (!dynamic) {
    throw InvalidFormatException();
  }

  for (; dynamic->d_tag != DT_NULL; ++dynamic) {
    switch (dynamic->d_tag) {
    case DT_PLTRELSZ:
      m_pltrelSize = dynamic->d_un.d_val;
      break;

    case DT_PLTGOT:
      m_pltgot = reinterpret_cast<uintptr_t *>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_STRTAB:
      m_strtab = reinterpret_cast<char *>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_SYMTAB:
      m_symtab = reinterpret_cast<ElfW(Sym) *>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_RELA:
      m_rela = reinterpret_cast<ElfW(Rela) *>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_RELAENT:
      m_relaEnt = dynamic->d_un.d_val;
      break;

    case DT_RELASZ:
      m_relaSize = dynamic->d_un.d_val;
      break;

    case DT_STRSZ:
      m_strtabSize = dynamic->d_un.d_val;
      break;

    case DT_SYMENT:
      m_symEnt = dynamic->d_un.d_val;
      break;

    case DT_INIT:
      m_init = reinterpret_cast<InitFini>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_FINI:
      m_fini = reinterpret_cast<InitFini>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_PLTREL:
      m_pltrel = dynamic->d_un.d_val;
      break;

    case DT_JMPREL:
      m_jmprel = reinterpret_cast<ElfW(Rel) *>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_INIT_ARRAY:
      m_initArray = reinterpret_cast<InitFini *>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_FINI_ARRAY:
      m_finiArray = reinterpret_cast<InitFini *>(addPtr(m_base, dynamic->d_un.d_ptr));
      break;

    case DT_INIT_ARRAYSZ:
      m_initArraySize = dynamic->d_un.d_val;
      break;

    case DT_FINI_ARRAYSZ:
      m_finiArraySize = dynamic->d_un.d_val;
      break;

    case DT_GNU_HASH:
      m_hash = reinterpret_cast<uint32_t *>(addPtr(m_base, dynamic->d_un.d_ptr));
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

  if (!m_hash || !m_strtab || !m_symtab || !m_strtabSize || !m_symEnt) {
    throw InvalidFormatException();
  }

  if (m_jmprel && (!m_pltrelSize || ((m_pltrel != DT_REL) && (m_pltrel != DT_RELA)))) {
    throw InvalidFormatException();
  }

  if (m_rela && (!m_relaEnt || !m_relaSize)) {
    throw InvalidFormatException();
  }
}

void ElfExecutable::processRelocation(const ElfW(Rel) * rel, ElfW(Addr) type) {
  auto entry = reinterpret_cast<void **>(addPtr(m_base, rel->r_offset));
  void *address;

  if (ELF64_R_TYPE(rel->r_info) != R_X86_64_RELATIVE) {
    auto offset = ELF64_R_SYM(rel->r_info) * m_symEnt;
    auto symbol = addPtr(m_symtab, offset);
    if (symbol->st_shndx == STN_UNDEF) {
      try {
        address = m_library->getSymbolAddress(m_strtab + symbol->st_name);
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
      address = addPtr(m_base, symbol->st_value);
    }
  }

  switch (ELF64_R_TYPE(rel->r_info)) {
  case REL_SYMBOLIC:
  case REL_GOT:
  case REL_PLT:
    *entry = address;
    break;

  case REL_RELATIVE:
    *entry = m_base;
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
  if (!m_relEnt) {
    m_relEnt = sizeof(ElfW(Rel));
  }

  for (size_t i = 0; i < m_relSize; i += m_relEnt) {
    processRelocation(addPtr(m_rel, i), DT_REL);
  }

  if (!m_relaEnt) {
    m_relaEnt = sizeof(ElfW(Rela));
  }

  for (size_t i = 0; i < m_relaSize; i += m_relaEnt) {
    processRelocation(reinterpret_cast<const ElfW(Rel) *>(addPtr(m_rela, i)), DT_RELA);
  }

  for (size_t i = 0; i < m_pltrelSize; i += (m_pltrel == DT_REL ? m_relEnt : m_relaEnt)) {
    processRelocation(addPtr(m_jmprel, i), m_pltrel);
  }
}

void ElfExecutable::uninitializeModule() {
  if (m_fini) {
    m_fini();
  }
}
} // namespace desktop
