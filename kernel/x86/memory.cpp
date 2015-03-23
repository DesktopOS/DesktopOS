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

void ArchSpecific::InvalidateTLB()
{
    __asm__ __volatile__ ("mov %%cr3,%%eax; mov %%eax,%%cr3": : :"eax");
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

void ArchSpecific::InvalidateTLB(void* address)
{
    __asm__ __volatile__ ("invlpg (%0)" : : "a" (address));
    std::atomic_thread_fence(std::memory_order_seq_cst);
}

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

void* Memory::GetBaseKernelAddressSpace()
{
    return reinterpret_cast<void*>(0xC0000000);
}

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

void Memory::PageFault(unsigned error, void* address)
{
    /// \todo Implement.
    Panic("Page fault");
}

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