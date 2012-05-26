/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Memory architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <memory.h>
using namespace Kernel;

unsigned ArchSpecific::m_gdt[12] = {
    0,
    0,
    0xFFFF,
    0xCF9A00,
    0xFFFF,
    0xCF9200,
    0xFFFF,
    0xCFFA00,
    0xFFFF,
    0xCFF200,
    0x68,
    0xC0808900
};

ArchSpecific::GdtRegister ArchSpecific::m_gdtr = {
    0xFFFF,
    ArchSpecific::m_gdt
};

unsigned ArchSpecific::m_kernelPageDir[1024] = { 0x90909090 };
unsigned ArchSpecific::m_physicalToVirtualPT[1024] = {};


void* ArchSpecific::GetBaseKernelAddressSpace()
{
    return reinterpret_cast<void*>(0xC0000000);
}

///
/// \brief Perform architecture-specific initialization.
///
/// Initializes the TSS and paging structures.
///
void ArchSpecific::Initialize()
{
    m_tss.ss0 = 0x10;
    Memory::m_lowPhysicalAddress = reinterpret_cast<void*>(0xc0000600);

    //
    // Clear the bottom page entry, which was used during the transition to
    // paging mode.
    //
    m_kernelPageDir[0] = 0;

    //
    // The top page maps a page table that in turn is used for temporarily
    // mapping arbitrary physical pages.
    //
    m_kernelPageDir[1023] = reinterpret_cast<unsigned>(reinterpret_cast<char*>(
                            &m_physicalToVirtualPT) - 0xC0000000);
    m_kernelPageDir[1023] |= PdeFlags::Present | PdeFlags::ReadWrite |
                             PdeFlags::Global | PdeFlags::Full;

    // Flush the TLB.
    __asm__ __volatile__ ("mov %%cr3, %%eax; mov %%eax, %%cr3": : :"eax");
}

void* Memory::AllocateKernelVirtual(size_t size, int permissions, int flags, void* base)
{
    unsigned baseAddress = reinterpret_cast<unsigned>(base);
    if (!size || (base && (baseAddress < 0xC0000000)))
    {
        throw InvalidParameterException();
    }

    // Round base down to appropriate boundary, and size up to a page boundary.
    if (flags & KernelVirtualFlags::LargePages)
    {
        baseAddress &= 0xFFC00000;
        size = AlignToBoundaryUp(size, 0x400000, 0x400000);
    }
    else
    {
        baseAddress &= 0xFFFFF000;
        size = AlignToBoundaryUp(size, 0x1000, 0x1000);
    }

    unsigned* processPageDir = ArchSpecific::m_kernelPageDir;
    if (ProcessManager::CurrentProcess && !ProcessManager::CurrentProcess->IsSystem())
    {
        processPageDir = ProcessManager::CurrentProcess->GetPageDirectory();
    }

    Lock lock(m_kernelVirtualLock);

    // If a base is specified, then see if that memory range is free.
    if (base)
    {
        if (flags & KernelVirtualFlags::LargePages)
        {
            // Loop through each PDE for the allocation range to see if any are already allocated.
            for (unsigned i = baseAddress / 0x400000; i < (baseAddress + size) / 0x400000; i++)
            {
                if (ArchSpecific::m_kernelPageDir[i] & ArchSpecific::PdeFlags::Present)
                {
                    goto akvmFailed;
                }
            }

            // If this point was reached, then the entire memory range is available.
            for (unsigned i = baseAddress / 0x400000; i < (baseAddress + size) / 0x400000; i++)
            {
                processPageDir[i] = ArchSpecific::m_kernelPageDir[i] =
                    reinterpret_cast<unsigned>(AllocatePhysical(0x400000));

                processPageDir[i] = ArchSpecific::m_kernelPageDir[i] |= 
                    ArchSpecific::PdeFlags::Present |
                    ArchSpecific::PdeFlags::Large |
                    ArchSpecific::PdeFlags::Full;

                if ((permissions & Permissions::Write))
                {
                    processPageDir[i] = ArchSpecific::m_kernelPageDir[i] |=
                        ArchSpecific::PdeFlags::ReadWrite;
                }

                if (flags & KernelVirtualFlags::AllowUserMode)
                {
                    processPageDir[i] = ArchSpecific::m_kernelPageDir[i] |=
                        ArchSpecific::PdeFlags::UserMode;
                }

                if (flags & KernelVirtualFlags::GlobalCache)
                {
                    processPageDir[i] = ArchSpecific::m_kernelPageDir[i] |=
                        ArchSpecific::PdeFlags::Global;
                }
            }
        }
        else
        {
            // Small pages were requested.
            if (PrvSmallVirtualKernelPageHelper(baseAddress, size, false, permissions, flags))
            {
                goto akvmFailed;
            }

            // The memory range is available, so allocate it this time.
            PrvSmallVirtualKernelPageHelper(baseAddress, size, true, permissions, flags);
        }

        // Success, so return the base address.
        return reinterpret_cast<void*>(baseAddress);

        //
        // If the requested memory range was not available and the memory was required to be based
        // at that location, then fail.
        //
akvmFailed:
        if (!(flags & KernelVirtualFlags::SuggestedBase))
        {
            throw OutOfMemoryException();
        }
    }

    // Non-based large page allocation.
    if (flags & KernelVirtualFlags::LargePages)
    {
        //
        // Loop through PDEs looking for a free range that can hold what we're
        // trying to allocate.
        //
        unsigned sizeRemaining = size;
        for (unsigned i = 769; i < 1024; i++)
        {
            if (ArchSpecific::m_kernelPageDir[i] & ArchSpecific::PdeFlags::Present)
            {
                // Reset the counter and proceed to the next PDE.
                sizeRemaining = size;
                continue;
            }
            else
            {
                sizeRemaining -= size;
                if (!sizeRemaining)
                {
                    //
                    // We found our range, so backtrack to the first PDE of the range
                    // and start looping.
                    //
                    for (unsigned n = i - (size - 1) / 0x400000; n <= i; n++)
                    {
                        processPageDir[i] = ArchSpecific::m_kernelPageDir[n] =
                            reinterpret_cast<unsigned>(AllocatePhysical(0x400000));

                        processPageDir[i] = ArchSpecific::m_kernelPageDir[n] |=
                            ArchSpecific::PdeFlags::Present |
                            ArchSpecific::PdeFlags::Large |
                            ArchSpecific::PdeFlags::Full;

                        if ((permissions & Permissions::Write))
                        {
                            processPageDir[i] = ArchSpecific::m_kernelPageDir[i] |=
                                ArchSpecific::PdeFlags::ReadWrite;
                        }

                        if (flags & KernelVirtualFlags::AllowUserMode)
                        {
                            processPageDir[i] = ArchSpecific::m_kernelPageDir[i] |=
                                ArchSpecific::PdeFlags::UserMode;
                        }

                        if (flags & KernelVirtualFlags::GlobalCache)
                        {
                            processPageDir[i] = ArchSpecific::m_kernelPageDir[i] |=
                                ArchSpecific::PdeFlags::Global;
                        }
                    }

                    // The memory was successfully allocated, so return the base address.
                    return reinterpret_cast<void*>(i * 0x400000);
                }
            }
        }
    }
    else
    {
        for (unsigned i = 0xC0400000; i <= (0xFFC00000 - size); )
        {
            unsigned base = PrvSmallVirtualKernelPageHelper(i, size, false, permissions, flags);
            if (!base)
            {
                PrvSmallVirtualKernelPageHelper(i, size, true, permissions, flags);
                return reinterpret_cast<void*>(i);
            }
            i = base;
        }
    }

    //
    // If this point was reached, there was no available range large enough
    // to service this allocation request.
    //
    throw OutOfMemoryException();
}