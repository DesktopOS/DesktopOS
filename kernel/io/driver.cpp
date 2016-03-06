/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Driver manager
*   Muon Kernel Core Component
**********************************************************/
#include <private/io.h>

namespace Muon::Kernel {

ModuleList Modules;
Spinlock ModulesLock(Irql::High);


Driver::Driver(const std::string &path, void *address)
    : Object("/System/Drivers/" + path.substr(path.find_last_of('/') + 1)),
    m_elf(new ElfExecutable(address))
{
    //
    // Determine the span of memory needed to load the driver.
    //
    uintptr_t lowest = -1;
    uintptr_t highest = 0;
    for (uint16_t i = 0; i < m_elf->Ehdr()->e_phnum; ++i)
    {
        auto phdr = m_elf->Phdr(i);
        if (phdr->p_type != PT_LOAD)
        {
            continue;
        }

        lowest = std::min(lowest, phdr->p_vaddr);
        highest = std::max(highest, phdr->p_vaddr + phdr->p_memsz);
    }

    //
    // Reserve a memory range for the driver.
    //
    auto base = ReserveMapping(highest - lowest);
    m_elf->Base(base);

    //
    // Commit pages and copy driver content into them.
    //
    for (uint16_t i = 0; i < m_elf->Ehdr()->e_phnum; ++i)
    {
        auto phdr = m_elf->Phdr(i);
        if (phdr->p_type != PT_LOAD)
        {
            continue;
        }

        //
        // Pages may be read-write, read-execute, read-only, or no access. Any other combination
        // (i.e. RWX) is prohibited.
        //
        MemoryPermissions permissions;
        if ((phdr->p_flags & (PF_W | PF_X)) == PF_W)
        {
            permissions = MemoryPermissions::ReadWrite;
        }
        else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X)
        {
            permissions = MemoryPermissions::ReadExecute;
        }
        else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R)
        {
            permissions = MemoryPermissions::Read;
        }
        else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == 0)
        {
            continue;
        }
        else
        {
            throw InvalidFormatException();
        }

        CommitPages(AddPtr(base, phdr->p_vaddr), phdr->p_memsz, permissions);

        //
        // Copy the driver contents into the new pages.
        //
        memcpy(AddPtr(base, phdr->p_vaddr), AddPtr(address, phdr->p_offset), phdr->p_filesz);

        //
        // If there is remaining valid memory not backed by file (e.g. bss), zero the contents.
        //
        if (phdr->p_filesz < phdr->p_memsz)
        {
            memset(AddPtr(base, phdr->p_vaddr + phdr->p_filesz), 0, phdr->p_memsz - phdr->p_filesz);
        }
    }

    auto _init = reinterpret_cast<_initFunction>(m_elf->GetSymbolAddress("_init"));
    auto initializeDriver = reinterpret_cast<InitializeDriverFunction>(m_elf->GetSymbolAddress("InitializeDriver"));
    if (!_init|| !initializeDriver)
    {
        throw UnresolvedSymbolException();
    }

    //
    // Add the driver to the loaded modules list.
    //
    {
        Lock::Region lock(ModulesLock);
        Modules.push_back(*m_elf.get());
    }

    //
    // Call _init, which will call global constructors. Then call InitializeDriver, which allows the
    // driver to perform initialization tasks.
    //
    _init();
    initializeDriver(MakeShared());
}


Driver::~Driver()
{
    if (m_elf && m_elf->is_linked())
    {
        Lock::Region lock(ModulesLock);
        Modules.erase(ModuleList::s_iterator_to(m_elf.get()));
    }
}


DriverRef Driver::Load(const std::string &path, void *address)
{
    return (new Driver(path, address))->MakeShared();
}


DriverRef Driver::MakeShared()
{
    Reference();
    return std::shared_ptr<Driver>(this, std::mem_fn(&Driver::Close));
}
}
