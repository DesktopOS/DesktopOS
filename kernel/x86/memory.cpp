/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Memory architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <algorithm>
#include <arch.h>
#include <exceptions.h>
#include <io.h>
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

volatile unsigned ArchSpecific::m_kernelPageDir[1024] = { 0x90909090 };
volatile unsigned ArchSpecific::m_physicalToVirtualPT[1024] = {};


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
    // The c0400000-c0800000 page also needs to map to its corresponding
    // physical page so boot drivers can be parsed.
    //
    m_kernelPageDir[769] = 0x400000;
    m_kernelPageDir[769] |= PdeFlags::Present | PdeFlags::ReadWrite |
                            PdeFlags::Global | PdeFlags::Full | PdeFlags::Large;

    //
    // The top page maps a page table that in turn is used for temporarily
    // mapping arbitrary physical pages.
    //
    m_kernelPageDir[1023] = reinterpret_cast<unsigned>(reinterpret_cast<volatile char*>(
                            &m_physicalToVirtualPT) - 0xC0000000);
    m_kernelPageDir[1023] |= PdeFlags::Present | PdeFlags::ReadWrite |
                             PdeFlags::Global | PdeFlags::Full;

    InvalidateTLB();

    //
    // Set the timer to fire once every 10 ms. This will be used for timer
    // rundowns as well as task switching.
    //
    Port::Write8(0x43, 0x36);
    Port::Write8(0x40, 11931 & 0xFF);
    Port::Write8(0x40, 11931 >> 8);
}

///
/// \brief Invalidate the entire translation look-aside buffer.
///
void ArchSpecific::InvalidateTLB()
{
    __asm__ __volatile__ ("mov %%cr3,%%eax; mov %%eax,%%cr3": : :"eax");
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

///
/// \brief Invalidate a specific page in the translation look-aside buffer.
///
/// \param address  : Page to invalidate.
///
void ArchSpecific::InvalidateTLB(void* address)
{
    __asm__ __volatile__ ("invlpg (%0)" : : "a" (address));
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

///
/// \brief Find an available memory range for allocation.
///
/// Called by AllocateKernelVirtual when allocating 4 KB pages.
///
/// \param base         : Base address to begin searching.
/// \param size         : Size of allocation.
/// \param doAllocation : Whether to perform the allocation or simply search.
/// \param permissions  : Permissions for memory range.
/// \param flags        : Allocation flags.
///
/// \return Address of allocated memory, or next address to check, or 0 on
///         failure.
///
unsigned ArchSpecific::SmallKernelPageAllocationHelper(unsigned base,
                                                       unsigned size,
                                                       bool doAllocation,
                                                       int permissions,
                                                       int flags)
{
    unsigned firstPDE = base / 0x400000;
    unsigned lastPDE = (base + size - 1) / 0x400000;
    lastPDE = std::min<int>(lastPDE, 1022);

    // Do some initial shallow checking to see if we find a full PDE.
    if (!doAllocation)
    {
        for (unsigned i = firstPDE; i <= lastPDE; i++)
        {
            if (m_kernelPageDir[i] & PdeFlags::Full)
            {
                return (i + 1) * 0x400000;
            }
        }
    }

    auto processPageDir = m_kernelPageDir;
    if (ProcessManager::CurrentProcess && !ProcessManager::CurrentProcess->IsSystem())
    {
        processPageDir = ProcessManager::CurrentProcess->GetPageDirectory();
    }

    for (unsigned i = firstPDE; i <= lastPDE; i++)
    {
        // If the entire 4 MB set is free, no need to do further checking on it.
        if (!doAllocation && !(m_kernelPageDir[i] & PdeFlags::Present))
        {
            continue;
        }

        // Allocate the page table (if needed), and map it.
        unsigned* pt;
        if (!(m_kernelPageDir[i] & PdeFlags::Present))
        {
            void* physical = Memory::AllocatePhysical(0x1000);
            pt = static_cast<unsigned*>(Memory::MapPhysical(physical));
            memset(pt, 0, 0x1000);

            processPageDir[i] = m_kernelPageDir[i] = reinterpret_cast<unsigned>(physical);
            processPageDir[i] = m_kernelPageDir[i] |= PdeFlags::Present | PdeFlags::ReadWrite;
        }
        else
        {
            pt = static_cast<unsigned*>(Memory::MapPhysical(reinterpret_cast<void*>(
                m_kernelPageDir[i] & 0xFFFFF000)));
        }

        //
        // If this is the first PDE, make sure the base is starting at the
        // correct place within the page table.
        //
        unsigned n = 0;
        if (i == firstPDE)
        {
            n = base % 0x400000 / 0x1000;
        }

        //
        // If this is the last PDE, make sure the PTEs are only checked up to
        // the correct point.
        //
        unsigned limit = 1023;
        if (i == lastPDE)
        {
            limit = (base + size - 1) % 0x400000 / 0x1000;
        }

        // Check each PTE to see whether or not the page is present.
        for (; n <= limit; n++)
        {
            if (doAllocation)
            {
                pt[n] = reinterpret_cast<unsigned>(Memory::AllocatePhysical(0x1000));
                pt[n] |= PdeFlags::Present;

                if ((permissions & Memory::Permissions::Write))
                {
                    pt[n] |= PdeFlags::ReadWrite;
                }

                if (flags & Memory::KernelVirtualFlags::AllowUserMode)
                {
                    pt[n] |= PdeFlags::UserMode;
                }

                if (flags & Memory::KernelVirtualFlags::GlobalCache)
                {
                    pt[n] |= PdeFlags::Global;
                }

                void* address = reinterpret_cast<void*>(i * 0x400000 + n * 0x1000);
                InvalidateTLB(address);
                memset(address, 0, 0x1000);
            }
            else
            {
                if (pt[n] & PdeFlags::Present)
                {
                    Memory::UnmapPhysical(pt);
                    return i * 0x400000 + (n + 1) * 0x1000;
                }
            }
        }

        if (doAllocation)
        {
            bool full = true;
            for (int n = 0; n < 1024; n++)
            {
                if (!(pt[n] & PdeFlags::Present))
                {
                    full = false;
                    break;
                }
            }

            if (full)
            {
                processPageDir[i] = m_kernelPageDir[i] |= PdeFlags::Full;
            }
        }

        Memory::UnmapPhysical(pt);
    }

    return 0;
}

///
/// \brief Allocate memory in the kernel-mode address space.
///
/// More bytes may be allocated than requested.
///
/// \param size         : Number of bytes to allocate.
/// \param permissions  : Permissions for memory range.
/// \param flags        : Allocation flags.
/// \param base         : Preferred base address for memory allocation.
///
/// \throw InvalidParameterException    : Size is 0, or preferred base address
///                                       is in user-mode
/// \throw OutOfMemoryException         : Allocation could not be fulfilled.
///
/// \return Pointer to allocated memory.
///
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
        size = AlignToBoundaryUp(size, 0x400000);
    }
    else
    {
        baseAddress &= 0xFFFFF000;
        size = AlignToBoundaryUp(size, 0x1000);
    }

    auto processPageDir = ArchSpecific::m_kernelPageDir;
    if (ProcessManager::CurrentProcess && !ProcessManager::CurrentProcess->IsSystem())
    {
        processPageDir = ProcessManager::CurrentProcess->GetPageDirectory();
    }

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
                    reinterpret_cast<unsigned>(AllocatePhysical(0x400000, 0, 0x400000));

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

                void* address = reinterpret_cast<void*>(i * 0x400000);
                ArchSpecific::InvalidateTLB(address);
                memset(address, 0, 0x400000);
            }
        }
        else
        {
            // Small pages were requested.
            if (ArchSpecific::SmallKernelPageAllocationHelper(baseAddress,
                                                              size,
                                                              false,
                                                              permissions,
                                                              flags))
            {
                goto akvmFailed;
            }

            // The memory range is available, so allocate it this time.
            ArchSpecific::SmallKernelPageAllocationHelper(baseAddress,
                                                          size,
                                                          true,
                                                          permissions,
                                                          flags);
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
        for (unsigned i = 770; i < 1024; i++)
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
                            reinterpret_cast<unsigned>(AllocatePhysical(0x400000, 0, 0x400000));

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

                        void* address = reinterpret_cast<void*>(n * 0x400000);
                        ArchSpecific::InvalidateTLB(address);
                        memset(address, 0, 0x400000);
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
            unsigned base = ArchSpecific::SmallKernelPageAllocationHelper(i,
                                                                          size,
                                                                          false,
                                                                          permissions,
                                                                          flags);
            if (!base)
            {
                ArchSpecific::SmallKernelPageAllocationHelper(i, size, true, permissions, flags);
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

///
/// \brief Get base address of kernel-mode address space.
///
/// \return Kernel-mode base address.
///
void* Memory::GetBaseKernelAddressSpace()
{
    return reinterpret_cast<void*>(0xC0000000);
}

///
/// \brief Map a physical page into memory.
///
/// \param physicalAddress  : Physical address to map.
/// \param size             : Size of memory to map, in bytes.
///
/// \throw OutOfMemoryException : There are no pages left for mapping.
///
/// \return Virtual address of mapped page.
///
void* Memory::MapPhysical(void* physicalAddress, size_t size)
{
    size = AlignToBoundaryUp(size, 0x1000);
    int pages = size / 0x1000;
    unsigned intAddress = reinterpret_cast<unsigned>(physicalAddress);
    unsigned offset = intAddress % 0x1000;
    intAddress = AlignToBoundaryDown(intAddress);

    //Lock lock(m_kernelVirtualLock);
    DisabledInterruptsRegion dir;

    for (int i = 0; i < 1024; i++)
    {
        bool found = true;
        for (int n = 0; n < pages; n++)
        {
            if (ArchSpecific::m_physicalToVirtualPT[i + n] & ArchSpecific::PdeFlags::Present)
            {
                i += n;
                found = false;
                break;
            }
        }

        if (!found)
        {
            continue;
        }

        for (int n = 0; n < pages; n++, intAddress += 0x1000)
        {
            ArchSpecific::m_physicalToVirtualPT[i + n] = intAddress;
            ArchSpecific::m_physicalToVirtualPT[i + n] |= ArchSpecific::PdeFlags::Present |
                                                          ArchSpecific::PdeFlags::ReadWrite |
                                                          ArchSpecific::PdeFlags::Global;

            void* address = reinterpret_cast<void*>(0xFFC00000 + (i + n) * 0x1000);
            ArchSpecific::InvalidateTLB(address);
        }

        return reinterpret_cast<void*>(0xFFC00000 + i * 0x1000 + offset);
    }

    throw OutOfMemoryException();
}

///
/// \brief Page fault handler.
///
/// \param error    : Action that caused the fault.
/// \param address  : Faulting address.
///
void Memory::PageFault(unsigned error, void* address)
{
    /// \todo Implement.
    Panic("Page fault");
}

///
/// \brief Unmap a previously mapped physical page.
///
/// \param address  : Virtual address returned by MapPhysical.
/// \param size     : Size of memory to unmap, in bytes.
///
/// \throw InvalidParameterException    : Specified address was not returned by
///                                       MapPhysical.
///
void Memory::UnmapPhysical(void* address, size_t size)
{
    size = AlignToBoundaryUp(size, 0x1000);
    int pages = size / 0x1000;
    unsigned intAddress = AlignToBoundaryDown(reinterpret_cast<unsigned>(address));
    if (intAddress < 0xFFC00000)
    {
        throw InvalidParameterException();
    }

    //Lock lock(m_kernelVirtualLock);
    DisabledInterruptsRegion dir;

    for (int i = 0; i < pages; i++, intAddress += 0x1000)
    {
        ArchSpecific::m_physicalToVirtualPT[(intAddress - 0xFFC00000) / 0x1000] = 0;
        ArchSpecific::InvalidateTLB(reinterpret_cast<void*>(intAddress));
    }
}

///
/// \brief Retrieve the physical address of a virtual page.
///
/// \param address  : Virtual address of page.
///
/// \throw NotImplementedException  : Specified address is not kernel-mode or
///                                   is not a large page.
///
/// \return Physical address of page.
///
void* Memory::VirtualToPhysical(volatile void* address)
{
    //Lock lock(m_kernelVirtualLock);
    DisabledInterruptsRegion dir;

    auto intAddress = reinterpret_cast<unsigned>(address);
    if (intAddress >= 0xC0000000)
    {
        if ((ArchSpecific::m_kernelPageDir[intAddress / 0x400000] & ArchSpecific::PdeFlags::Present) &&
            (ArchSpecific::m_kernelPageDir[intAddress / 0x400000] & ArchSpecific::PdeFlags::Large))
        {
            return reinterpret_cast<void*>(
                (ArchSpecific::m_kernelPageDir[intAddress / 0x400000] & 0xFFFFF000) +
                intAddress % 0x400000);
        }
        else
        {
            throw NotImplementedException();
        }
    }
    else
    {
        throw NotImplementedException();
    }
}