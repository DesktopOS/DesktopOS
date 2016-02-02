/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Descriptor table support
*   Muon Kernel Core Component
**********************************************************/
#include <internal/kernel.h>
#include <internal/runtime.h>

namespace Muon::Kernel {

struct GdtRegister
{
    uint16_t Limit;
    uint64_t Base;
} Packed(2);

struct Tss
{
    uint32_t Reserved;
    void *Rsp0;
    uint64_t Rsp1;
    uint64_t Rsp2;
    uint64_t Reserved2;
    uint64_t Ist1;
    uint64_t Ist2;
    uint64_t Ist3;
    uint64_t Ist4;
    uint64_t Ist5;
    uint64_t Ist6;
    uint64_t Ist7;
    uint64_t Reserved3;
    uint16_t Reserved4;
    uint16_t IoMapAddress;
} Packed(4);

uint64_t InitialGdt[4] Aligned(16);

GdtRegister GdtRegister =
{
    .Limit = sizeof(InitialGdt) - 1
};

Tss InitialTss;
}
