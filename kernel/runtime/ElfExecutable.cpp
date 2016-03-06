/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   ELF executable loader
*   Muon Kernel Core Component
**********************************************************/
#include <private/runtime.h>

namespace Muon {


ElfExecutable::ElfExecutable(const void *image)
    : m_base(nullptr), m_ehdr(reinterpret_cast<const ElfEhdr *>(image)), m_strtab(nullptr),
    m_symtab(nullptr), m_symtabsize(0)
{
    if ((Ehdr()->e_ident[EI_MAG0] != ELFMAG0) || (Ehdr()->e_ident[EI_MAG1] != ELFMAG1) ||
        (Ehdr()->e_ident[EI_MAG2] != ELFMAG2) || (Ehdr()->e_ident[EI_MAG3] != ELFMAG3)/* ||
        (Ehdr()->e_ident[EI_CLASS] != m_class) || (Ehdr()->e_ident[EI_DATA] != ELFDATA2LSB) ||
        (Ehdr()->e_ident[EI_VERSION] != EV_CURRENT) || (Ehdr()->e_machine != m_machine) ||
        (Ehdr()->e_version != EV_CURRENT) || !Ehdr()->e_phoff || !Ehdr()->e_phentsize ||
        !Ehdr()->e_phnum || !Ehdr()->e_shnum*/)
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


const ElfPhdr *ElfExecutable::Phdr(uint16_t index)
{
    return reinterpret_cast<const ElfPhdr *>(AddPtr(Ehdr(), Ehdr()->e_phoff + Ehdr()->e_phentsize * index));
}


void *ElfExecutable::GetSymbolAddress(const std::string &name)
{
    /*auto symbol = symTab;
    auto upper = symbol + symTabSz / symEnt;
    for (; symbol < upper; symbol++)
    {
    }
*/
    return nullptr;
}


void ElfExecutable::Strtab(const char *strtab)
{
    m_strtab = strtab;
}


void ElfExecutable::Symtab(const ElfSym *symtab, size_t size)
{
    m_symtab = symtab;
    m_symtabsize = size;
}


/*void ElfInfo::InitializeDynamicSegment(unsigned offset)
{
    while (auto dynamic = reinterpret_cast<ElfDyn*>(image + offset))
    {
        switch (dynamic->d_tag)
        {
        case DT_NULL:
            // DT_NULL entry indicates end of dynamic segment. Time for validation.

            if (!strTab || !symTab || !strSz || (symEnt != sizeof(ElfSym)))
            {
                DbgPrintf("DT_STRTAB=%u, DT_SYMTAB=%u, DT_STRSZ=%u, DT_SYMENT=%u", strTab, symTab, strSz, symEnt);
                throw InvalidFormatException();
            }

            if (rel && (!relSz || (relEnt != sizeof(ElfRel))))
            {
                DbgPrintf("DT_REL with DT_RELSZ=%u, DT_RELENT=%u", relSz, relEnt);
                throw InvalidFormatException();
            }

            if (jmpRel && (!pltRelSz || (pltRel != DT_REL)))
            {
                DbgPrintf("DT_JMPREL with DT_PLTRELSZ=%u, DT_PLTREL=%u", pltRelSz, pltRel);
                throw InvalidFormatException();
            }

            return;

        case DT_NEEDED:
            // Ignore.
            break;

        case DT_PLTRELSZ:
            pltRelSz = dynamic->d_un.d_ptr;
            break;

        case DT_PLTGOT:
            pltGot = AddPtr(base, dynamic->d_un.d_ptr);
            break;

        case DT_STRTAB:
            // STRTAB contains all strings.
            strTab = image + dynamic->d_un.d_ptr;
            break;

        case DT_SYMTAB:
            // SYMTAB - contains symbol names.
            symTab = reinterpret_cast<ElfSym*>(AddPtr(image, dynamic->d_un.d_ptr));
            break;

        case DT_RELA:
        case DT_RELASZ:
        case DT_RELAENT:
            // For now, RELA is not supported.
            throw NotImplementedException();

        case DT_STRSZ:
            strSz = dynamic->d_un.d_ptr;

        case DT_SYMENT:
            // SYMENT - size of a symbol entry.
            symEnt = dynamic->d_un.d_ptr;
            break;

        case DT_REL:
            rel = AddPtr<ElfRel*>(base, dynamic->d_un.d_ptr);
            break;

        case DT_RELSZ:
            relSz = dynamic->d_un.d_ptr;
            break;

        case DT_RELENT:
            relEnt = dynamic->d_un.d_ptr;
            break;

        case DT_PLTREL:
            pltRel = dynamic->d_un.d_ptr;
            break;

        case DT_JMPREL:
            jmpRel = AddPtr<ElfRel*>(base, dynamic->d_un.d_ptr);
            break;

            // Other types are ignored.
        }

        offset += 8;
    }
}

void ElfInfo::ProcessRelocations(unsigned relType)
{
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
}
*/
}
