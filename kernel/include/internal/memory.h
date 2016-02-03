/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Memory manager (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>

namespace Muon::Kernel
{
    typedef uint64_t PhysicalAddress;

    constexpr unsigned PageSize = 0x1000;

    void *GetBaseKernelAddressSpace();
    void InitializePageDatabase(uintptr_t highestAvailable, uintptr_t topOfRange);
}
