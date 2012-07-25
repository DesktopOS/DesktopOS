/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Executable loader
*   Desktop Kernel Core Component
**********************************************************/
#include <elf.h>
#include <exceptions.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;

char* Loader::m_kernelStrtab = nullptr;
ElfSymbol* Loader::m_kernelSymtab = nullptr;
size_t Loader::m_kernelSymtabSize = 0;


///
/// \brief Initialize ElfInfo structure.
///
ElfInfo::ElfInfo()
    : base(nullptr), entry(nullptr), got(nullptr), image(nullptr), jumpRelocation(nullptr),
    number(0), pltRelocationSize(0), relocation(nullptr), relocationSize(0), string(nullptr),
    symbol(nullptr), type(Type::Library)
{
}

///
/// \brief Retrieve ElfRelocation type.
///
/// \return ElfRelocation type.
///
ElfRelocation::Type ElfRelocation::GetType()
{
    return static_cast<ElfRelocation::Type>(info & 0xFF);
}

///
/// \brief Retrieve ElfSymbol binding type.
///
/// \return Binding type.
///
ElfSymbol::BindingType ElfSymbol::GetBinding()
{
    return static_cast<ElfSymbol::BindingType>(info >> 4);
}

///
/// \brief Parse an executable and perform dynamic linking.
///
/// \param elfInfo  : Information about the executable.
///
/// \throw UnresolvedSymbolException    : A symbol could not be resolved.
///
void Loader::ParseElf(ElfInfo* elfInfo)
{
    ElfHeader* header = reinterpret_cast<ElfHeader*>(elfInfo->image);

    // For each ELF segment...
    for (int i = 0; i < header->num_phs; i++)
    {
        ElfSegment* segment = reinterpret_cast<ElfSegment*>(
            elfInfo->image + header->phtab_offset + header->phtab_ent_size * i);

        if (segment->type == ElfSegment::Type::PT_DYNAMIC)
        {
            ElfDynamic* dynamic;
            unsigned offset = segment->offset;
            while ((dynamic = reinterpret_cast<ElfDynamic*>(elfInfo->image + offset)))
            {
                if (dynamic->type == ElfDynamic::Type::DT_NULL)
                {
                    // DT_NULL entry indicates end of dynamic segment.
                    break;
                }
                else if (dynamic->type == ElfDynamic::Type::DT_PLTRELSZ)
                {
                    elfInfo->pltRelocationSize = dynamic->ptr;
                }
                else if (dynamic->type == ElfDynamic::Type::DT_PLTGOT)
                {
                    elfInfo->got = reinterpret_cast<unsigned*>(elfInfo->base + dynamic->ptr);
                }
                else if (dynamic->type == ElfDynamic::Type::DT_STRTAB)
                {
                    // STRTAB contains all strings.
                    elfInfo->string = elfInfo->image + dynamic->ptr;
                }
                else if (dynamic->type == ElfDynamic::Type::DT_SYMTAB)
                {
                    // SYMTAB - contains symbol names.
                    elfInfo->symbol = elfInfo->image + dynamic->ptr;
                }
                else if (dynamic->type == ElfDynamic::Type::DT_REL)
                {
                    elfInfo->relocation = reinterpret_cast<ElfRelocation*>(
                        elfInfo->base + dynamic->ptr);
                }
                else if (dynamic->type == ElfDynamic::Type::DT_RELSZ)
                {
                    elfInfo->relocationSize = dynamic->ptr;
                }
                else if (dynamic->type == ElfDynamic::Type::DT_JMPREL)
                {
                    elfInfo->jumpRelocation = reinterpret_cast<ElfRelocation*>(
                        elfInfo->base + dynamic->ptr);
                }
                // Other types are ignored.

                offset += 8;
            }
          
            if (elfInfo->relocation && (elfInfo->type == ElfInfo::Type::Driver))
            {
                for (auto relocation = elfInfo->relocation;
                     relocation < (elfInfo->relocation + elfInfo->relocationSize / sizeof(ElfRelocation));
                     relocation++)
                {
                    auto symbol = reinterpret_cast<ElfSymbol*>(
                        elfInfo->symbol + ((relocation->info >> 8) * 16));

                    unsigned* gotEntry = reinterpret_cast<unsigned*>(elfInfo->base + relocation->offset);

                    if (symbol->value && (reinterpret_cast<void*>(symbol->value)
                        < Memory::GetBaseKernelAddressSpace()))
                    {
                        symbol->value += reinterpret_cast<unsigned>(elfInfo->base);
                    }
                    else if (symbol->name)
                    {
                        bool found = false;
                        for (auto kernelSymbol = m_kernelSymtab;
                             kernelSymbol < (m_kernelSymtab + m_kernelSymtabSize / sizeof(ElfSymbol));
                             kernelSymbol++)
                        {
                            if ((kernelSymbol->GetBinding() == ElfSymbol::BindingType::STB_GLOBAL) ||
                                (kernelSymbol->GetBinding() == ElfSymbol::BindingType::STB_WEAK))
                            {
                                if (!strcmp(elfInfo->string + symbol->name, m_kernelStrtab + kernelSymbol->name))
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
                                    elfInfo->string + symbol->name, symbol->name, symbol->value, symbol->index, symbol->info);
                            throw UnresolvedSymbolException();
                        }
                    }

                    auto type = relocation->GetType();
                    switch (type)
                    {
                    case ElfRelocation::Type::R_386_32:
                    case ElfRelocation::Type::R_386_GLOB_DAT:
                        *gotEntry += symbol->value;
                        break;
                    case ElfRelocation::Type::R_386_PC32:
                        *gotEntry = *gotEntry + symbol->value - (unsigned)gotEntry;
                        break;
                    case ElfRelocation::Type::R_386_RELATIVE:
                        *gotEntry += reinterpret_cast<ptrdiff_t>(elfInfo->base);
                        break;
                    default:
                        DbgPrintf("Unhandled relocation type '%d' while loading driver '%ws'", type, elfInfo->name.c_str());
                    }
                }
            }

            if (elfInfo->jumpRelocation && (elfInfo->type == ElfInfo::Type::Driver))
            {
                for (auto relocation = elfInfo->jumpRelocation;
                     relocation < elfInfo->jumpRelocation + elfInfo->pltRelocationSize / sizeof(ElfRelocation);
                     relocation++)
                {
                    auto symbol = reinterpret_cast<ElfSymbol*>(elfInfo->symbol + ((relocation->info >> 8) * 16));
                    unsigned* gotEntry = reinterpret_cast<unsigned*>(elfInfo->base + relocation->offset);
                    if (symbol->value)
                    {
                        *gotEntry = reinterpret_cast<unsigned>(elfInfo->base + symbol->value);
                    }
                    else
                    {
                        bool found = false;
                        for (auto kernelSymbol = m_kernelSymtab;
                             kernelSymbol < m_kernelSymtab + m_kernelSymtabSize / sizeof(ElfSymbol);
                             kernelSymbol++)
                        {
                            if ((kernelSymbol->GetBinding() == ElfSymbol::BindingType::STB_GLOBAL) ||
                                (kernelSymbol->GetBinding() == ElfSymbol::BindingType::STB_WEAK))
                            {
                                if (!strcmp(elfInfo->string + symbol->name, m_kernelStrtab + kernelSymbol->name))
                                {
                                    *gotEntry = kernelSymbol->value;
                                    found = true;
                                    break;
                                }
                            }
                        }

                        if (!found)
                        {
                            DbgPrintf("Could not resolve symbol: %s", elfInfo->string + symbol->name);
                            throw UnresolvedSymbolException();
                        }
                    }
                }
            }
        }
        else if(segment->type == ElfSegment::Type::PT_LOAD)
        {
            // Copy into memory at the base address specified by the executable.
            if (elfInfo->type == ElfInfo::Type::Driver)
            {
                if (elfInfo->base)
                {
                    Memory::AllocateKernelVirtual(segment->mem_size,
                        Memory::Permissions::Read | Memory::Permissions::Write | Memory::Permissions::Execute,
                        Memory::KernelVirtualFlags::GlobalCache,
                        reinterpret_cast<void*>(elfInfo->base + segment->virt_adr));
                }
                else
                {
                    elfInfo->base = reinterpret_cast<char*>(Memory::AllocateKernelVirtual(segment->mem_size,
                        Memory::Permissions::Read | Memory::Permissions::Write | Memory::Permissions::Execute,
                        Memory::KernelVirtualFlags::GlobalCache));
                    
                    DbgPrintf("Driver '%s' loaded; .text = 0x%x", elfInfo->name.c_str(), elfInfo->base + (unsigned)header->entry);
                }

                memcpy((void*)(elfInfo->base + segment->virt_adr), (elfInfo->image + segment->offset), segment->disk_size);
            }
        }
    }
}