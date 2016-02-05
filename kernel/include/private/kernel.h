/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Core kernel support (private)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>
#include <exception>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    void TerminateHandler();

    extern uint64_t GdtBsp[4] Aligned(16);
}
