/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Boot and early initialization (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cassert>
#include <internal/memory.h>
#include <muon/types.h>

extern void *__executable_start Weak;
extern void *__kernel_mapping_start Weak;

namespace Muon::Kernel::Boot
{
    int InitializationThread(void *context);
    void InitializeBootProcessor();
    void InitializeConsole();
    void InitializeDebugging();
    void InitializeExceptionHandling();
    void InitializeIo();
    void InitializeMemory();
    void InitializeObjectManager();
    void InitializePageDatabase(physaddr_t highestAvailable, physaddr_t topOfRange);
    void InitializeProcessManager();
    void MarkPageRangeFree(physaddr_t address, size_t size);
    void MarkPageRangeInUse(physaddr_t address, size_t size);
    void *PhysicalAddressToVirtual(physaddr_t address);

    template <class T> physaddr_t VirtualAddressToPhysical(T address)
    {
        auto addr = reinterpret_cast<uintptr_t>(address);
        auto start = reinterpret_cast<uintptr_t>(&__kernel_mapping_start);
        assert(addr >= start);
        return addr - start;
    }

    extern uintptr_t InitialStack[0x200];
}
