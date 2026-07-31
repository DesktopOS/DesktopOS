/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Driver manager
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/io.h>

namespace Desktop::Kernel
{

    ElfExecutable KernelExecutable("Kernel", &__executable_start);
    ModuleList Modules;
    Spinlock ModulesLock(Irql::High);

    Driver::Driver(const std::string &path, void *address)
        : Object("/System/Drivers/" + path.substr(path.find_last_of('/') + 1)), m_addDevice(nullptr),
          m_elf(new ElfExecutable(GetName().c_str(), address, &KernelExecutable)),
          m_state(State::Uninitialized), m_unload(nullptr)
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

            if (phdr->p_flags & (PF_R | PF_W | PF_X))
            {
                //
                // Create a local copy of the PT_LOAD headers which reference accessible memory. This is
                // important during driver unload when the driver backing memory may not be available.
                //
                m_phdrs.push_back(*phdr);
            }

            lowest = std::min(lowest, phdr->p_vaddr);
            highest = std::max(highest, phdr->p_vaddr + phdr->p_memsz);
        }

        //
        // Reserve a memory range for the driver.
        //
        m_size = highest - lowest;
        auto base = ReserveMapping(m_size);

        //
        // Keep the driver object alive as long as the driver is loaded.
        //
        Reference();

        m_state = State::Reserved;
        DbgPrintf("Driver '%s' loaded at %p", GetName().c_str(), base);

        try
        {
            //
            // Commit pages and copy driver content into them.
            //
            for (auto phdr = m_phdrs.cbegin(); phdr != m_phdrs.cend(); ++phdr)
            {
                CommitPages(AddPtr(base, phdr->p_vaddr), phdr->p_memsz, MemoryPermissions::ReadWrite);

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

                //
                // Pages may be read-write, read-execute, read-only, or no access. Any other combination
                // (i.e. RWX) is prohibited.
                //
                MemoryPermissions permissions;
                if ((phdr->p_flags & (PF_W | PF_X)) == PF_W)
                {
                    //
                    // Region is already protected as read-write.
                    //
                    continue;
                }
                else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X)
                {
                    permissions = MemoryPermissions::ReadExecute;
                }
                else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R)
                {
                    permissions = MemoryPermissions::Read;
                }
                else
                {
                    throw InvalidFormatException();
                }

                ProtectPages(AddPtr(base, phdr->p_vaddr), phdr->p_memsz, permissions);
            }

            //
            // Set the new base address of the image. The original mapping is not used beyond this point.
            //
            m_elf->Base(base);

            //
            // Process the dynamic segment and relocations. After this, the image can be executed.
            //
            m_elf->ProcessDynamic();
            m_elf->ProcessRelocations();

            //
            // Resolve driver exports.
            //
            auto initializeDriver = reinterpret_cast<void (*)(DriverRef)>(
                m_elf->GetSymbolAddress("InitializeDriver"));

            try
            {
                m_addDevice = reinterpret_cast<void (*)(ObjectRef)>(m_elf->GetSymbolAddress("AddDevice"));
                m_unload = reinterpret_cast<void (*)()>(m_elf->GetSymbolAddress("UnloadDriver"));
            }
            catch (UnresolvedSymbolException)
            {
                //
                // These functions are not required.
                //
            }

            //
            // Add the driver to the loaded modules list.
            //
            {
                Lock::Region lock(ModulesLock);
                Modules.push_back(*m_elf.get());
            }

            //
            // Call the initialization routine specified in the dynamic segment.
            //
            m_elf->InitializeModule();
            m_state = State::InitCalled;

            //
            // Call the driver initialization function.
            //
            initializeDriver(MakeShared<Driver>());
        }
        catch (...)
        {
            Unload();
            throw;
        }

        m_state = State::Initialized;
        InitializationComplete();
    }

    void Driver::AddDevice(ObjectRef device)
    {
        if (m_state < State::Initialized)
        {
            throw NotReadyException();
        }

        if (!m_addDevice)
        {
            throw NotImplementedException();
        }

        m_addDevice(device);
    }

    DriverRef Driver::Load(const std::string &path, void *address)
    {
        return (new Driver(path, address))->MakeShared<Driver>();
    }

    void Driver::Unload()
    {
        if (m_state >= State::Initialized)
        {
            if (m_unload)
            {
                m_unload();
            }
        }

        if (m_state >= State::InitCalled)
        {
            m_elf->UninitializeModule();
        }

        if (m_state >= State::Reserved)
        {
            if (m_elf->is_linked())
            {
                Lock::Region lock(ModulesLock);
                Modules.erase(ModuleList::s_iterator_to(*m_elf.get()));
            }

            for (auto phdr = m_phdrs.cbegin(); phdr != m_phdrs.cend(); ++phdr)
            {
                DecommitPages(AddPtr(m_elf->Base(), phdr->p_vaddr), phdr->p_memsz);
            }
        }
    }
}
