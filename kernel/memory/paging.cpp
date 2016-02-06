/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Paging support
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

Pte *GetPte(void *address, int level)
{
    const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
    constexpr uintptr_t offset1 = 0xffffff0000000000;
    constexpr uintptr_t offset2 = offset1 + 0x7f80000000;
    constexpr uintptr_t offset3 = offset2 + 0x3fc00000;
    constexpr uintptr_t offset4 = offset3 + 0x1fe000;
    constexpr uintptr_t mask4 = 0x1ff;
    constexpr uintptr_t mask3 = 0x3fe00;
    constexpr uintptr_t mask2 = 0x7fc0000;
    constexpr uintptr_t mask1 = 0xff8000000;
    
    switch (level)
    {
    case 4:
        return reinterpret_cast<Pte *>(offset4 + ((addr >> 39) & mask4));

    case 3:
        return reinterpret_cast<Pte *>(offset3 + ((addr >> 39) & mask4) + ((addr >> 30) & mask3));

    case 2:
        return reinterpret_cast<Pte *>(offset2 + ((addr >> 39) & mask4) + ((addr >> 30) & mask3) + ((addr >> 21) & mask2));

    case 1:
        return reinterpret_cast<Pte *>(offset1 + ((addr >> 39) & mask4) + ((addr >> 30) & mask3) + ((addr >> 21) & mask2) + ((addr >> 12) & mask1));

    default:
        assert(false);
        return nullptr;
    }
}
}
