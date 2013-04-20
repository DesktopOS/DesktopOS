/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Memory manager
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <kernel.h>

namespace Kernel
{
    class Process;

    class Memory
    {
        friend class ArchSpecific;
        friend class Boot;

    public:
        enum Permissions
        {
            Read = 1,
            Write = 2,
            Execute = 4
        };

        enum KernelVirtualFlags
        {
            AllowUserMode = 1,
            LargePages = 2,
            GlobalCache = 4,
            SmallPages = 8,
            SuggestedBase = 0x10
        };

        enum PhysicalFlags
        {
            LowAddress = 1
        };

        static void* AllocateKernelVirtual(size_t size,
                                           int permissions,
                                           int flags = 0,
                                           void* base = nullptr);

        static void* AllocatePhysical(size_t size, int flags = 0, unsigned align = 0x1000);
        static void* GetBaseKernelAddressSpace();
        static size_t GetFree();
        static size_t GetTotal();
        static void* MapPhysical(void* physicalAddress, size_t size = 0x1000);
        static void PageFault(unsigned error, void* address);
        static void UnmapPhysical(void* address, size_t size = 0x1000);
        static void* VirtualToPhysical(volatile void* address);

    private:
        static void ReservePhysical(void* physicalAddress, size_t size, unsigned align = 0x1000);

        static std::atomic<size_t> m_freePhysical;
        static Lock::Standard m_kernelVirtualLock;
        static void* m_lowPhysicalAddress;
        static Lock::Standard m_physicalLock;
        static unsigned m_physicalPage[32768];
        static std::atomic<size_t> m_totalPhysical;
    };
}