/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Core kernel support
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>

namespace Muon::Kernel
{
    enum class Irql : uint64_t
    {
        Normal = 0,
        Dispatch = 2,
        Timer = 0xd,
        Ipi = 0xe,
        High = 0xf
    };
}
