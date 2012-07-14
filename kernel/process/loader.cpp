/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Executable loader
* Desktop Core Component
****************************************/
#include <cstddef>
#include <debug.h>
#include <deque>
#include <exception>
#include <exceptions.h>
#include <io.h>
#include <memory.h>
#include <process.h>
#include <runtime.h>
#include <vector>
using namespace Kernel;
using namespace std;

unsigned char* psKernel;
char* psKernelStrtab;
unsigned psKernelSize;
unsigned psNextElf;
extern LoadedDriver ioLoadedDrivers[];

char* Loader::m_kernelStrtab = nullptr;
ElfSymbol* Loader::m_kernelSymtab = nullptr;
size_t Loader::m_kernelSymtabSize = 0;

ElfInfo::ElfInfo()
: base(0), entry(0), got(0), image(0), jumpRelocation(0), number(0), pltRelocationSize(0),
  relocation(0), relocationSize(0), resolve(0), string(0), symbol(0)
{
}

bool ElfInfo::operator==(const std::string& rhs)
{
    return name == rhs;
}

bool ElfInfo::operator==(const ElfInfo& rei)
{
    return number == rei.number;
}

bool ElfInfo::operator== (unsigned rhs)
{
    return number == rhs;
}

ElfRelocation::Type ElfRelocation::GetType()
{
    return static_cast<ElfRelocation::Type>(info & 0xFF);
}

ElfSymbol::BindingType ElfSymbol::GetBinding()
{
    return static_cast<ElfSymbol::BindingType>(info >> 4);
}

void Kernel::LoadLibrary(const std::string& name, int flags)
{
    Process* currentProcess = ProcessManager::CurrentProcess;
    /*vector<ElfInfo>::iterator itr = find(currentProcess->library.begin(), psCurrentProcess->library.end(), name);
    if (itr != psCurrentProcess->library.end())
    {
        return;
    }*/

    ObjectRAII file = Open(name);
    fileoffset size = file->GetSize();
    char* image = new char[size];
    file->Read(image, size);

    ElfHeader* elf = (ElfHeader*)image;
    if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
    {
        delete[] image;
        throw InvalidFormatException();
    }

    if ((elf->bitness != 1) 										// 32-bit
        || (elf->endian != 1) 										// Little endian
        || (elf->ver_1 != 1)										// ELF version 1
        || (elf->file_type != 3)									// Library
        || (elf->machine != 3)										// i386
        || (elf->ver_2 != 1))										// ELF version 1
    {
        delete[] image;
        throw InvalidFormatException();
    }

    ElfInfo elfInfo;
    elfInfo.name = name;
    elfInfo.image = image;
    elfInfo.type = ElfInfo::Type::Library;
    elfInfo.number = psNextElf++;
    //currentProcess->library.push_back(elfInfo);

    //ParseElf(&currentProcess->library.back(), flags);
    delete[] image;
}

void Kernel::LoadExecutable(const std::string& name)
{
    DbgPrintf("Loading executable '%s'", name.c_str());

    Process* currentProcess = ProcessManager::CurrentProcess;
    ObjectRAII file = Open(name);
    fileoffset size = file->GetSize();
    char* image = new char[size];
    file->Read(image, size);

    ElfHeader* elf = (ElfHeader*)image;
    if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
    {
        delete[] image;
        throw InvalidFormatException();
    }

    if ((elf->bitness != 1) 										// 32-bit
        || (elf->endian != 1) 										// Little endian
        || (elf->ver_1 != 1)										// ELF version 1
        || (elf->file_type != 2)									// Executable
        || (elf->machine != 3)										// i386
        || (elf->ver_2 != 1))										// ELF version 1
    {
        delete[] image;
        throw InvalidFormatException();
    }

    ElfInfo elfInfo;
    elfInfo.name = name;
    elfInfo.image = image;
    elfInfo.type = ElfInfo::Type::Program;
    elfInfo.entry = elf->entry;
    /*currentProcess->elfInfo = elfInfo;

    ParseElf(&currentProcess->elfInfo);*/
    delete[] image;
}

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
            while (dynamic = reinterpret_cast<ElfDynamic*>(elfInfo->image + offset))
            {
                // DT_NULL entry indicates end of dynamic segment.
                if (dynamic->type == ElfDynamic::Type::DT_NULL)
                {
                    break;
                }
                //
                // DT_NEEDED indicates the name of a library that should be loaded. Drivers can't
                // load other libraries.
                //
                else if ((dynamic->type == ElfDynamic::Type::DT_NEEDED) &&
                         (elfInfo->type != ElfInfo::Type::Driver))
                {
                    //libs.push_back(dyn->ptr);
                }
                else if (dynamic->type == ElfDynamic::Type::DT_PLTRELSZ)
                {
                    elfInfo->pltRelocationSize = dynamic->ptr;
                }
                else if (dynamic->type == ElfDynamic::Type::DT_PLTGOT)
                {
                    elfInfo->got = reinterpret_cast<unsigned*>(elfInfo->base + dynamic->ptr);

                    //
                    // If doing delayed symbol resolution, copy the user-mode resolution code into
                    // the process address space.
                    //
                    /*if (flags & LOADER_DELAYED_RESOLVE)
                    {
                        if (!psCurrentProcess->elfInfo.resolve)
                        {
                            psCurrentProcess->elfInfo.resolve = AllocateUserVirtualMemory();
                            memcpy(psCurrentProcess->elfInfo.resolve, (void*)user_resolve_symbol, 4096);
                        }
                        (elfInfo->got+1) = elfInfo->number;
                        (elfInfo->got+2) = (unsigned)psCurrentProcess->elfInfo.resolve;
                    }*/
                }
                // STRTAB contains all strings.
                else if (dynamic->type == ElfDynamic::Type::DT_STRTAB)
                {
                    elfInfo->string = elfInfo->image + dynamic->ptr;
                }
                // SYMTAB - contains symbol names.
                else if (dynamic->type == ElfDynamic::Type::DT_SYMTAB)
                {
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

            /*while (!libs.empty())
            {
                unsigned lib = libs.front();
                libs.pop_front();
                std::string loadPath("/Boot Disk/Desktop/Libraries/");
                loadPath.append(elfInfo->string + lib + 3, strlen(elfInfo->string + lib + 3) - 3);
                LoadLibrary(loadPath);
            }*/
          
            if (elfInfo->relocation && (elfInfo->type == ElfInfo::Type::Driver))
            {
                for (auto relocation = elfInfo->relocation;
                     relocation < (elfInfo->relocation + elfInfo->relocationSize / sizeof(ElfRelocation));
                     relocation++)
                {
                    auto symbol = reinterpret_cast<ElfSymbol*>(
                        elfInfo->symbol + ((relocation->info >> 8) * 16));

                    unsigned* gotEntry = reinterpret_cast<unsigned*>(elfInfo->base + relocation->offset);

                    if (symbol->value && (symbol->value < 0xc0000000))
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
                            //DbgPrintf("Symbol '%s', binding=%u", m_kernelStrtab + kernelSymbol->name, kernelSymbol->GetBinding());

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
                        Panic("Unhandled relocation type while loading driver", (void*)type, (void*)relocation->offset);
                    }
                }
            }

            /*if (elfInfo->relocation && (elfInfo->type == ElfInfo::LIBRARY))
            {
                ElfRelocation *rel, *psRel;
                ElfSymbol *sym, *psSym;
                for (char* i = elfInfo->relocation; i < elfInfo->relocation + elfInfo->relocationSize; i += 8)
                {
                    rel = (ElfRelocation*)i;
                    sym = (ElfSymbol*)(elfInfo->symbol + ((rel->info >> 8) * 16));
                    unsigned* gotEntry = (unsigned*)(rel->offset + base);

                    for (char* i = psCurrentProcess->elfInfo.relocation; i < psCurrentProcess->elfInfo.relocation + psCurrentProcess->elfInfo.relocationSize; i += 8)
                    {
                        psRel = (ElfRelocation*)i;
                        psSym = (ElfSymbol*)(psCurrentProcess->elfInfo.symbol + ((psRel->info >> 8) * 16));
                        if (CompareString(elfInfo->string + sym->name, psCurrentProcess->elfInfo.string + psSym->name))
                        {
                            if (sym->value)
                            {
                                unsigned* oldval = (unsigned*)(sym->value + base);
                                unsigned* newval = (unsigned*)psRel->offset;
                                *newval = *oldval;
                            }
                            *gotEntry = psRel->offset;
                            break;
                        }
                    }
                    if (!*gotEntry)
                    {
                        if (sym->value)
                        {
                            *gotEntry = sym->value + base;
                        }
                        else
                        {
                            //*gotEntry = (unsigned)ResolveSymbolByName(elfInfo->string + sym->name);
                        }
                    }
                }
            }*/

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

            /*if (elfInfo->jumpRelocation && (elfInfo->type == ElfInfo::LIBRARY))
            {
                ElfRelocation* rel;
                ElfSymbol* sym;
                for (char* i = elfInfo->jumpRelocation; i < elfInfo->jumpRelocation + elfInfo->pltRelocationSize; i += 8)
                {
                    rel = (ElfRelocation*)i;
                    sym = (ElfSymbol*)(elfInfo->symbol + ((rel->info >> 8) * 16));
                    unsigned* gotEntry = (unsigned*)(rel->offset + base);
                    *gotEntry = (sym->value ? sym->value : *gotEntry) + base;
                }
            }*/
        }
        else if(segment->type == ElfSegment::Type::PT_LOAD)
        {
            //
            // Copy into memory at the base address specified by the executable.
            //
            /*if (elfInfo->type == ElfInfo::EXECUTABLE)
            {
                AllocateUserVirtualMemory(seg->mem_size, NONE, (void*)seg->virt_adr);
                memcpy((void*)seg->virt_adr, (img + seg->offset), seg->disk_size);
            }
            else*/ if (elfInfo->type == ElfInfo::Type::Driver)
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
                    /*if (currentLoadedDriver++ < 10)
                    {
                        CopyString(ioLoadedDrivers[currentLoadedDriver].name, elfInfo->name.c_str(), 32);
                        //ioLoadedDrivers[currentLoadedDriver].address = reinterpret_cast<void*>(base + (unsigned)elf->entry);
                    }*/
                }

                memcpy((void*)(elfInfo->base + segment->virt_adr), (elfInfo->image + segment->offset), segment->disk_size);
            }
            /*else
            {
                if (base)
                {
                    AllocateUserVirtualMemory(seg->mem_size, NONE, (void*)(seg->virt_adr + base));
                }
                else
                {
                    //base = (unsigned)AllocateUserVirtualMemory(seg->mem_size);
                    //DbgPrintf("Library '%s' loaded; .text = 0x%x", elfInfo->name.c_str(), base + (unsigned)elf->entry);
                }
                memcpy((void*)(base + seg->virt_adr), (img + seg->offset), seg->disk_size);
            }*/
        }
    }
}

void* Kernel::ResolveSymbolByName(char* name)
{
    DbgPrintf("ResolveSymbolByName '%s'", name);
    ElfInfo* lib;
    ElfSymbol* sym;
    vector<ElfInfo>::iterator itr;

    /*for (itr = psCurrentProcess->library.begin(); itr != psCurrentProcess->library.end(); ++itr)
    {
        lib = &*itr;
        for (char* i=lib->symbol; i<lib->string; i += 16)
        {
            sym = (ElfSymbol*)i;
            if (sym->info >> 4 == 1)
            {
                if (CompareString(name, lib->string + sym->name)) {
                    return (void*)(lib->base + sym->value);
                }
            }
        }
    }*/
    return 0;
}

void* Kernel::ResolveSymbol(unsigned library, unsigned index)
{
    ElfInfo* lib;
    ElfInfo* elfInfo;
    vector<ElfInfo>::iterator itr;
    if (library)
    {
        /*vector<ElfInfo>::iterator itr = find(psCurrentProcess->library.begin(), psCurrentProcess->library.end(), library);
        if (itr == psCurrentProcess->library.end())
            CrashProcess(psCurrentProcess, "Library not found", library);*/

        elfInfo = &*itr;
    }
    /*else
        elfInfo = &psCurrentProcess->elfInfo;

    ElfRelocation* rel = (ElfRelocation*)(elfInfo->jumpRelocation + index/8 * 8);
    ElfSymbol* sym = (ElfSymbol*)(elfInfo->symbol + (rel->info >> 8) * 16);
    unsigned length = StringLength(elfInfo->string + sym->name) + 1;
    char* name = new char[length];
    CopyString(name, elfInfo->string + sym->name, length);

    for (itr = psCurrentProcess->library.begin(); itr != psCurrentProcess->library.end(); ++itr)
    {
        lib = &*itr;
        for (char* i=lib->symbol; i<lib->string; i += 16)
        {
            sym = (ElfSymbol*)i;
            if ((sym->info >> 4 == 1) || (sym->info >> 4 == 2))
            {
                if (CompareString(name, lib->string + sym->name))
                {
                    *(elfInfo->got + index/8 + 3) = lib->base + sym->value;
                    delete[] name;
                    return (void*)(lib->base + sym->value);
                }
            }
        }
    }*/
    //delete[] name;
    CrashProcess(ProcessManager::CurrentProcess, "Library function not found", index);
    return 0;
}
