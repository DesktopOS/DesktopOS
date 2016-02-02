/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Memory manager (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <atomic>
#include <cstdint>
#include <internal/runtime.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    typedef uint64_t PhysicalAddress;

    constexpr unsigned PageSize = 0x1000;

    void *GetBaseKernelAddressSpace();
    size_t GetFreePageCount();
    size_t GetTotalPageCount();
    void ReservePhysicalMemory(PhysicalAddress address, size_t size);

    extern std::atomic<size_t> FreePageCount;
    extern char *KernelStrtab;
    extern ElfSym *KernelSymtab;
    extern size_t KernelSymtabSize;
    extern size_t TotalPageCount;
}
