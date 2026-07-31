/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot and early initialization (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cassert>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/memory.h>
#include <muon/types.h>

extern void *__executable_start Weak;
extern void *__kernel_mapping_start Weak;

namespace Desktop::Kernel::Boot
{
    struct GdtRegister
    {
        uint16_t Limit;
        uint64_t Base;
    } Packed(2);

    struct ApStartupData
    {
        //
        // TempGdt must be 16 byte-aligned, and ApStartupData is page-aligned.
        //
        uint32_t TempGdt[12];
        uint32_t *Gdt;
        void (*InitializeProcessor)();
        ProcessorControlBlock *Pcb;
        uint32_t PageDirectory;
        GdtRegister Gdtr;
        volatile bool InitFinished;
    };

    int InitializationThread(void *context);
    void InitializeConsole();
    void InitializeDebugging();
    void InitializeDriverDatabase(const char *configuration);
    void InitializeExceptionHandling();
    void InitializeHyperspace(ProcessorControlBlock *pcb);
    void InitializeIo();
    void InitializeKernel();
    void InitializeMemory();
    void InitializeObjectManager();
    void InitializePageDatabase(physaddr_t highestAvailable, physaddr_t topOfRange);
    void InitializeProcessManager();
    void InitializeProcessors();
    void MarkPageRangeFree(physaddr_t address, size_t size);
    void MarkPageRangeInUse(physaddr_t address, size_t size);
    void *PhysicalAddressToVirtual(physaddr_t address);

    template <class T>
    physaddr_t VirtualAddressToPhysical(T address)
    {
        auto addr = reinterpret_cast<uintptr_t>(address);
        auto start = reinterpret_cast<uintptr_t>(&__kernel_mapping_start);
        assert(addr >= start);
        return addr - start;
    }

    extern uintptr_t InitialStack[0x600];
    extern void *StartApCode;
    extern ApStartupData *StartApData;
}
