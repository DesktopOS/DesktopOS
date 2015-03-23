/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Executable loader
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <elf.h>
#include <exceptions.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;

const int ElfHeader::EI_NIDENT;
char* Loader::m_kernelStrtab = nullptr;
ElfSymbol* Loader::m_kernelSymtab = nullptr;
size_t Loader::m_kernelSymtabSize = 0;


void ElfHeader::Validate(ElfInfo& elfInfo)
{
    if ((e_ident[EI_MAG_0] != ELFMAG0) || (e_ident[EI_MAG_1] != ELFMAG1) ||
        (e_ident[EI_MAG_2] != ELFMAG2) || (e_ident[EI_MAG_3] != ELFMAG3) ||
        (e_ident[EI_CLASS] != NativeClass()) || (e_ident[EI_DATA] != ELFDATA2LSB) ||
        (e_ident[EI_VERSION] != EV_CURRENT) || (e_machine != NativeMachine()) ||
        (e_version != EV_CURRENT) || !e_phoff || !e_shoff || !e_ehsize || !e_phentsize ||
        !e_phnum || !e_shentsize || !e_shnum)
    {
        throw InvalidFormatException();
    }
}


ElfInfo::ElfInfo()
    : base(nullptr), entry(nullptr), image(nullptr), jmpRel(nullptr), pltGot(nullptr),
    pltRel(ElfDynamic::Type::DT_NULL), pltRelSz(0), rel(nullptr), relEnt(0), relSz(0), strSz(0),
    strTab(nullptr), symEnt(0), symTab(nullptr), symTabSz(0), type(Type::Library)
{
}

void* ElfInfo::GetSymbolAddress(const std::string& name)
{
    auto symbol = symTab;
    auto upperBound = symbol + symTabSz / symEnt;
    for (; symbol < upperBound; symbol++)
    {
        if ((symbol->GetBinding() == ElfSymbol::BindingType::STB_GLOBAL) &&
            (!strcmp(name.c_str(), strTab + symbol->st_name)))
        {
            return reinterpret_cast<void*>(reinterpret_cast<size_t>(base) +
                reinterpret_cast<size_t>(symbol->st_value));
        }
    }

    return nullptr;
}

void ElfInfo::InitializeDynamicSegment(unsigned offset)
{
    while (auto dynamic = reinterpret_cast<ElfDynamic*>(image + offset))
    {
        switch (dynamic->type)
        {
        case ElfDynamic::Type::DT_NULL:
            // DT_NULL entry indicates end of dynamic segment. Time for validation.

            if (!strTab || !symTab || !strSz || (symEnt != sizeof(ElfSymbol)))
            {
                DbgPrintf("DT_STRTAB=%u, DT_SYMTAB=%u, DT_STRSZ=%u, DT_SYMENT=%u", strTab, symTab, strSz, symEnt);
                throw InvalidFormatException();
            }

            if (rel && (!relSz || (relEnt != sizeof(ElfRelocation))))
            {
                DbgPrintf("DT_REL with DT_RELSZ=%u, DT_RELENT=%u", relSz, relEnt);
                throw InvalidFormatException();
            }

            if (jmpRel && (!pltRelSz || (pltRel != ElfDynamic::Type::DT_REL)))
            {
                DbgPrintf("DT_JMPREL with DT_PLTRELSZ=%u, DT_PLTREL=%u", pltRelSz, pltRel);
                throw InvalidFormatException();
            }

            return;

        case ElfDynamic::Type::DT_NEEDED:
            // Ignore.
            break;

        case ElfDynamic::Type::DT_PLTRELSZ:
            pltRelSz = dynamic->ptr;
            break;

        case ElfDynamic::Type::DT_PLTGOT:
            pltGot = AddPtr(base, dynamic->ptr);
            break;

        case ElfDynamic::Type::DT_STRTAB:
            // STRTAB contains all strings.
            strTab = image + dynamic->ptr;
            break;

        case ElfDynamic::Type::DT_SYMTAB:
            // SYMTAB - contains symbol names.
            symTab = reinterpret_cast<ElfSymbol*>(AddPtr(image, dynamic->ptr));
            break;

        case ElfDynamic::Type::DT_RELA:
        case ElfDynamic::Type::DT_RELASZ:
        case ElfDynamic::Type::DT_RELAENT:
            // For now, RELA is not supported.
            throw NotImplementedException();

        case ElfDynamic::Type::DT_STRSZ:
            strSz = dynamic->ptr;

        case ElfDynamic::Type::DT_SYMENT:
            // SYMENT - size of a symbol entry.
            symEnt = dynamic->ptr;
            break;

        case ElfDynamic::Type::DT_REL:
            rel = AddPtr<ElfRelocation*>(base, dynamic->ptr);
            break;

        case ElfDynamic::Type::DT_RELSZ:
            relSz = dynamic->ptr;
            break;

        case ElfDynamic::Type::DT_RELENT:
            relEnt = dynamic->ptr;
            break;

        case ElfDynamic::Type::DT_PLTREL:
            pltRel = static_cast<ElfDynamic::Type>(dynamic->ptr);
            break;

        case ElfDynamic::Type::DT_JMPREL:
            jmpRel = AddPtr<ElfRelocation*>(base, dynamic->ptr);
            break;

            // Other types are ignored.
        }

        offset += 8;
    }
}

void ElfInfo::ProcessRelocations(ElfDynamic::Type relType)
{
    ElfRelocation* relocation;
    ElfRelocation* upperBound;

    if (relType == ElfDynamic::Type::DT_REL)
    {
        if (!rel)
        {
            return;
        }

        relocation = rel;
        upperBound = relocation + relSz / relEnt;
    }
    else if (relType == ElfDynamic::Type::DT_JMPREL)
    {
        if (!jmpRel)
        {
            return;
        }

        relocation = jmpRel;
        upperBound = relocation + pltRelSz / sizeof(ElfRelocation);
    }
    else
    {
        throw InvalidParameterException();
    }
/*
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
    }*/
}

ElfSymbol* ElfRelocation::GetSymbol(ElfInfo* elfInfo)
{
    return reinterpret_cast<ElfSymbol*>(elfInfo->symTab + (info >> 8) * elfInfo->symEnt);
}

ElfRelocation::Type ElfRelocation::GetType()
{
    return static_cast<ElfRelocation::Type>(info & 0xFF);
}

ElfSymbol::BindingType ElfSymbol::GetBinding()
{
    return static_cast<ElfSymbol::BindingType>(st_info >> 4);
}

void Loader::ParseElf(ElfInfo& elfInfo)
{
    if (elfInfo.type != ElfInfo::Type::Driver)
    {
        throw NotImplementedException();
    }

    ElfHeader* header = reinterpret_cast<ElfHeader*>(elfInfo.image);
    header->Validate(elfInfo);

    for (int i = 0; i < header->e_shnum; i++)
    {
        auto section = reinterpret_cast<ElfSection*>(
            elfInfo.image + header->e_shoff + header->e_shentsize * i);

        if (section->type == ElfSection::Type::SHT_DYNSYM)
        {
            elfInfo.symTabSz = section->size;
        }
    }

    if (!elfInfo.symTabSz)
    {
        throw InvalidFormatException();
    }

    // For each ELF segment...
    for (int i = 0; i < header->e_phnum; i++)
    {
        ElfSegment* segment = reinterpret_cast<ElfSegment*>(
            elfInfo.image + header->e_phoff + header->e_phentsize * i);

        if (segment->type == ElfSegment::Type::PT_DYNAMIC)
        {
            elfInfo.InitializeDynamicSegment(segment->offset);
            elfInfo.ProcessRelocations(ElfDynamic::Type::DT_REL);
            elfInfo.ProcessRelocations(ElfDynamic::Type::DT_JMPREL);
        }
        else if(segment->type == ElfSegment::Type::PT_LOAD)
        {
            // Copy into memory at the base address specified by the executable.
            if (elfInfo.base)
            {
                Memory::AllocateKernelVirtual(segment->mem_size,
                    Memory::Permissions::Read | Memory::Permissions::Write | Memory::Permissions::Execute,
                    Memory::KernelVirtualFlags::GlobalCache,
                    AddPtr(elfInfo.base, segment->virt_adr));
            }
            else
            {
                elfInfo.base = reinterpret_cast<char*>(Memory::AllocateKernelVirtual(segment->mem_size,
                    Memory::Permissions::Read | Memory::Permissions::Write | Memory::Permissions::Execute,
                    Memory::KernelVirtualFlags::GlobalCache));
                
                //DbgPrintf("Driver '%s' loaded; .text = 0x%x", elfInfo.name.c_str(), elfInfo.base + (unsigned)header->e_entry);
            }

            memcpy(AddPtr(elfInfo.base, segment->virt_adr),
                   elfInfo.image + segment->offset,
                   segment->disk_size);
        }
    }
}