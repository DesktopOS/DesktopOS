/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Memory manager (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/runtime.h>
#include <muon/types.h>

namespace Muon::Kernel {

struct Pte
{
    uint64_t Present : 1;
    uint64_t Write : 1;
    uint64_t Supervisor : 1;
    uint64_t WriteThrough : 1;
    uint64_t CacheDisable : 1;
    uint64_t Accessed : 1;
    uint64_t Ignored : 1;
    uint64_t Reserved : 1;
    uint64_t Ignored2: 4;
    uint64_t Pfn : 40;
    uint64_t Ignored3: 11;
    uint64_t Nx : 1;
} Packed(8);
}
