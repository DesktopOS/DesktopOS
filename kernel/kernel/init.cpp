/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel initialization
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel::Boot {

struct GdtRegister
{
    uint16_t Limit;
    uint64_t Base;
} Packed(2);


GdtRegister GdtRegister =
{
    .Limit = sizeof(GdtBsp) - 1
};


uintptr_t InitialStack[0x200] Aligned(PageSize);


void KernelInitialize()
{
    std::set_terminate(&TerminateHandler);
}
}
