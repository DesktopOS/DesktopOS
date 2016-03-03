/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Descriptor table support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

uintptr_t PanicStackBsp[0x600] Aligned(PageSize);

struct Tss
{
    uint32_t Reserved;
    void *Rsp0;
    uint64_t Rsp1;
    uint64_t Rsp2;
    uint64_t Reserved2;
    void *Ist1;
    void *Ist2;
    void *Ist3;
    void *Ist4;
    void *Ist5;
    void *Ist6;
    void *Ist7;
    uint64_t Reserved3;
    uint16_t Reserved4;
    uint16_t IoMapAddress;
} Packed(4);


uint32_t GdtBsp[8] Aligned(16) =
{
    0,
    0,
    0,          // Kernel code
    0x00209b00, // Kernel code
    0x67,       // TSS
    0x80008900, // TSS
    0xffffffff  // TSS
};

IdtEntry Idt[256] Aligned(8);

Tss TssBsp =
{
    .Ist1 = PanicStackBsp + 0x5fe
};
}
