/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Paging support
*   Muon Kernel Core Component
**********************************************************/
#include <internal/memory.h>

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

volatile Pte KernelPdpt[512] Aligned(PageSize);
volatile Pte KernelPml4[512] Aligned(PageSize);
}
