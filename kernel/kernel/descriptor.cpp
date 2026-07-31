/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Descriptor table support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel
{

    uintptr_t PanicStackBsp[0x600] Aligned(PageSize);

    uint32_t GdtBsp[12] Aligned(16) =
        {
            0,
            0,
            0,          // Kernel code (0x8)
            0x00209b00, // Kernel code
            0xffff,     // Kernel 32-bit code (0x10)
            0xcf9a00,   // Kernel 32-bit code
            0xffff,     // Kernel data (0x18)
            0xcf9300,   // Kernel data
            0x67,       // TSS (0x20)
            0x80008900, // TSS
            0xffffffff  // TSS
    };

    IdtEntry Idt[256] Aligned(8);

    Tss TssBsp =
        {
            .Ist1 = PanicStackBsp + 0x5fe};
}
