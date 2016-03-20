/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   ELF executable loader
*   Muon Kernel Core Component
**********************************************************/
#include <private/runtime.h>

namespace Muon {


ElfExecutable::ElfExecutable(const void *image, ElfExecutable *library)
    : m_base(nullptr), m_ehdr(reinterpret_cast<const ElfEhdr *>(image)), m_fini(nullptr),
    m_finiArray(nullptr), m_finiArraySize(0), m_hash(nullptr), m_init(nullptr),
    m_initArray(nullptr), m_initArraySize(0), m_jmprel(nullptr), m_library(library),
    m_pltgot(nullptr), m_pltrel(0), m_pltrelSize(0), m_rel(nullptr), m_rela(nullptr), m_relaEnt(0),
    m_relaSize(0), m_relEnt(0), m_relSize(0), m_strtab(nullptr), m_strtabSize(0), m_symEnt(0),
    m_symtab(nullptr)
{
    if ((Ehdr()->e_ident[EI_MAG0] != ELFMAG0) || (Ehdr()->e_ident[EI_MAG1] != ELFMAG1) ||
        (Ehdr()->e_ident[EI_MAG2] != ELFMAG2) || (Ehdr()->e_ident[EI_MAG3] != ELFMAG3) ||
        (Ehdr()->e_ident[EI_CLASS] != m_class) || (Ehdr()->e_ident[EI_DATA] != ELFDATA2LSB) ||
        (Ehdr()->e_ident[EI_VERSION] != EV_CURRENT) || (Ehdr()->e_machine != m_machine) ||
        (Ehdr()->e_version != EV_CURRENT) || !Ehdr()->e_phoff || !Ehdr()->e_phentsize ||
        !Ehdr()->e_phnum || !Ehdr()->e_shnum)
    {
        throw InvalidFormatException();
    }
}


void ElfExecutable::Base(void *base)
{
    m_base = base;
}


const ElfEhdr *ElfExecutable::Ehdr()
{
    return m_ehdr;
}


void *ElfExecutable::GetSymbolAddress(const std::string &name)
{
    auto s = reinterpret_cast<const unsigned char *>(name.c_str());
    uint32_t h1 = 5381;
    for (auto c = *s; c != '\0'; c = *++s)
    {
        h1 = h1 * 33 + c;
    }

    uint32_t numBitmasks = m_hash[2];
    auto bitmasks = reinterpret_cast<const uintptr_t *>(&m_hash[4]);
    uint32_t c = sizeof(uintptr_t) * 8;
    auto bitmask_word = bitmasks[(h1 / c) & (numBitmasks - 1)];
    auto hashbit1 = h1 & (c - 1);
    auto hashbit2 = ((h1 >> m_hash[3]) & (c - 1));
    if (!((bitmask_word >> hashbit1) & (bitmask_word >> hashbit2) & 1))
    {
        DbgPrintf("Missing symbol: '%s'", name.c_str());
        throw UnresolvedSymbolException();
    }

    auto buckets = reinterpret_cast<const uint32_t *>(&bitmasks[numBitmasks]);
    uint32_t numBuckets = m_hash[0];
    auto n = buckets[h1 % numBuckets];
    if (n == 0)
    {
        DbgPrintf("Missing symbol: '%s'", name.c_str());
        throw UnresolvedSymbolException();
    }

    auto sym = AddPtr(m_symtab, n * m_symEnt);
    auto hashvals = &buckets[numBuckets];
    auto hashval = &hashvals[n - m_hash[1]];
    for (h1 &= ~1;; sym = AddPtr(sym, m_symEnt))
    {
        auto h2 = *hashval++;
        if ((h1 == (h2 & ~1)) && !strcmp(name.c_str(), m_strtab + sym->st_name))
        {
            return reinterpret_cast<void *>(sym->st_value);
        }

        if (h2 & 1)
        {
            DbgPrintf("Missing symbol: '%s'", name.c_str());
            throw UnresolvedSymbolException();
        }
    }
}

const ElfPhdr *ElfExecutable::Phdr(uint16_t index)
{
    return reinterpret_cast<const ElfPhdr *>(AddPtr(Ehdr(), Ehdr()->e_phoff + Ehdr()->e_phentsize * index));
}


void ElfExecutable::ProcessDynamic()
{
    ElfDyn *dynamic = nullptr;
    for (uint16_t i = 0; i < Ehdr()->e_phnum; ++i)
    {
        auto phdr = Phdr(i);
        if (phdr->p_type == PT_DYNAMIC)
        {
            dynamic = reinterpret_cast<ElfDyn *>(AddPtr(m_base, phdr->p_vaddr));
            break;
        }
    }

    if (!dynamic)
    {
        throw InvalidFormatException();
    }

    for (; dynamic->d_tag != DT_NULL; ++dynamic)
    {
        switch (dynamic->d_tag)
        {
        case DT_PLTRELSZ:
            m_pltrelSize = dynamic->d_un.d_val;
            break;

        case DT_PLTGOT:
            m_pltgot = reinterpret_cast<uintptr_t *>(AddPtr(m_base, dynamic->d_un.d_ptr));
            break;

        case DT_STRTAB:
            m_strtab = reinterpret_cast<char *>(AddPtr(m_base, dynamic->d_un.d_ptr));
            break;

        case DT_SYMTAB:
            m_symtab = reinterpret_cast<ElfSym *>(AddPtr(m_base, dynamic->d_un.d_ptr));
            break;

        case DT_RELA:
            m_rela = reinterpret_cast<ElfRela *>(AddPtr(m_base, dynamic->d_un.d_ptr));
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
            m_init = reinterpret_cast<InitFunction>(AddPtr(m_base, dynamic->d_un.d_ptr));
            break;

        case DT_FINI:
            m_fini = reinterpret_cast<InitFunction>(AddPtr(m_base, dynamic->d_un.d_ptr));
            break;

        case DT_PLTREL:
            m_pltrel = dynamic->d_un.d_val;
            break;

        case DT_JMPREL:
            m_jmprel = reinterpret_cast<ElfRel *>(AddPtr(m_base, dynamic->d_un.d_ptr));
            break;

        case DT_INIT_ARRAY:
            m_initArray = reinterpret_cast<InitFunction *>(AddPtr(m_base, dynamic->d_un.d_ptr));
            break;

        case DT_FINI_ARRAY:
            m_finiArray = reinterpret_cast<InitFunction *>(AddPtr(m_base, dynamic->d_un.d_ptr));
            break;

        case DT_INIT_ARRAYSZ:
            m_initArraySize = dynamic->d_un.d_val;
            break;

        case DT_FINI_ARRAYSZ:
            m_finiArraySize = dynamic->d_un.d_val;
            break;

        case DT_GNU_HASH:
            m_hash = reinterpret_cast<uint32_t *>(AddPtr(m_base, dynamic->d_un.d_ptr));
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

    if (!m_hash || !m_strtab || !m_symtab || !m_strtabSize || !m_symEnt)
    {
        throw InvalidFormatException();
    }

    if (m_jmprel && (!m_pltrelSize || ((m_pltrel != DT_REL) && (m_pltrel != DT_RELA))))
    {
        throw InvalidFormatException();
    }

    if (m_rela && (!m_relaEnt || !m_relaSize))
    {
        throw InvalidFormatException();
    }
}


void ElfExecutable::ProcessRelocation(const ElfRel *rel, size_t type)
{
    auto entry = reinterpret_cast<void **>(AddPtr(m_base, rel->r_offset));
    void *address;
    if (ELF64_R_TYPE(rel->r_info) != R_X86_64_RELATIVE)
    {
        auto offset = ELF64_R_SYM(rel->r_info) * m_symEnt;
        auto symbol = AddPtr(m_symtab, offset);
        if (symbol->st_shndx == STN_UNDEF)
        {
            try
            {
                address = m_library->GetSymbolAddress(m_strtab + symbol->st_name);
            }
            catch (UnresolvedSymbolException)
            {
                //
                // Weak symbols may remain unbound.
                //
                if (ELF64_ST_BIND(symbol->st_info) == STB_WEAK)
                {
                    address = nullptr;
                }
                else
                {
                    throw;
                }
            }
        }
        else
        {
            address = AddPtr(m_base, symbol->st_value);
        }
    }

    switch (ELF64_R_TYPE(rel->r_info))
    {
    case R_X86_64_64:
    case R_X86_64_GLOB_DAT:
    case R_X86_64_JUMP_SLOT:
        *entry = address;
        break;

    case R_X86_64_RELATIVE:
        *entry = AddPtr(m_base, reinterpret_cast<uintptr_t>(*entry));
        break;

    default:
        DbgPrintf("Unknown relocation offset=%p, info=%lx", rel->r_offset, rel->r_info);
    }

    if (type == DT_RELA)
    {
        auto rela = reinterpret_cast<const ElfRela *>(rel);
        *entry = AddPtr(*entry, rela->r_addend);
    }
}


void ElfExecutable::ProcessRelocations()
{
    if (!m_relEnt)
    {
        m_relEnt = sizeof(ElfRel);
    }

    for (size_t i = 0; i < m_relSize; i += m_relEnt)
    {
        ProcessRelocation(AddPtr(m_rel, i), DT_REL);
    }

    if (!m_relaEnt)
    {
        m_relaEnt = sizeof(ElfRela);
    }

    for (size_t i = 0; i < m_relaSize; i += m_relaEnt)
    {
        ProcessRelocation(reinterpret_cast<const ElfRel *>(AddPtr(m_rela, i)), DT_RELA);
    }

    for (size_t i = 0; i < m_pltrelSize; i += (m_pltrel == DT_REL ? m_relEnt : m_relaEnt))
    {
        ProcessRelocation(AddPtr(m_jmprel, i), m_pltrel);
    }
}


#if 0
    ElfRel* relocation;
    ElfRel* upper;

    if (relType == DT_REL)
    {
        if (!rel)
        {
            return;
        }

        relocation = rel;
        upper = relocation + relSz / relEnt;
    }
    else if (relType == DT_JMPREL)
    {
        if (!jmpRel)
        {
            return;
        }

        relocation = jmpRel;
        upper = relocation + pltRelSz / sizeof(ElfRel);
    }
    else
    {
        throw InvalidParameterException();
    }

    for (; relocation < upperBound; relocation++)
    {
        auto symbol = relocation->GetSymbol(this);
        auto pltGotEntry = reinterpret_cast<unsigned*>(base + relocation->offset);

        if (symbol->value && (reinterpret_cast<void*>(symbol->value)
            < Memory::GetBaseKernelAddressSpace()))
        {
            symbol->value += reinterpret_cast<unsigned>(base);
        }
        else if (symbol->name)
        {
            bool found = false;
            for (auto kernelSymbol = Loader::m_kernelSymtab;
                 kernelSymbol < (Loader::m_kernelSymtab + Loader::m_kernelSymtabSize / sizeof(ElfSymbol));
                 kernelSymbol++)
            {
                if ((kernelSymbol->GetBinding() == ElfSymbol::BindingType::STB_GLOBAL) ||
                    (kernelSymbol->GetBinding() == ElfSymbol::BindingType::STB_WEAK))
                {
                    if (!strcmp(strTab + symbol->name, Loader::m_kernelStrtab + kernelSymbol->name))
                    {
                        symbol->value = kernelSymbol->value;
                        found = true;
                        break;
                    }
                }
            }

            if (!found)
            {
                DbgPrintf("Could not resolve symbol: %s, sym.name=0x%x, sym.value=0x%x, sym.index=0x%x, sym.info=0x%x",
                        strTab + symbol->name, symbol->name, symbol->value, symbol->index, symbol->info);
                throw UnresolvedSymbolException();
            }
        }

        auto type = relocation->GetType();
        switch (type)
        {
        case ElfRelocation::Type::R_386_NONE:
        case ElfRelocation::Type::R_386_COPY:
            // Ignore.
            break;

        case ElfRelocation::Type::R_386_32:
            *pltGotEntry += symbol->value;
            break;

        case ElfRelocation::Type::R_386_PC32:
            *pltGotEntry += symbol->value - reinterpret_cast<unsigned>(pltGotEntry);
            break;

        case ElfRelocation::Type::R_386_GOT32:
        case ElfRelocation::Type::R_386_PLT32:
        case ElfRelocation::Type::R_386_GOTOFF:
        case ElfRelocation::Type::R_386_GOTPC:
            throw NotImplementedException();

        case ElfRelocation::Type::R_386_GLOB_DAT:
        case ElfRelocation::Type::R_386_JMP_SLOT:
            *pltGotEntry = symbol->value;
            break;

        case ElfRelocation::Type::R_386_RELATIVE:
            *pltGotEntry += reinterpret_cast<ptrdiff_t>(base);
            break;

        default:
            throw InvalidFormatException();
        }
    }
#endif
}
