/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Descriptor table support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/descriptor.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>

namespace desktop::kernel {

uintptr_t PanicStackBsp[0x600] Aligned(kPageSize);

// The user descriptors are appended rather than inserted. The application processor startup path
// patches the TSS descriptor by index (see startProcessor), and boot.asm and startup.S name the
// kernel selectors numerically, so nothing above the TSS may move.
uint32_t GdtBsp[16] Aligned(16) = {
    0,          0,
    0,          // Kernel code (kKernelCodeSelector)
    0x00209b00, // Kernel code
    0xffff,     // Kernel 32-bit code (0x10)
    0xcf9a00,   // Kernel 32-bit code
    0xffff,     // Kernel data (kKernelDataSelector)
    0xcf9300,   // Kernel data
    0x67,       // TSS (kTssSelector)
    0x80008900, // TSS
    0xffffffff, // TSS
    0,          // TSS
    0xffff,     // User data (kUserDataSelector), DPL 3
    0x00cff300, // User data
    0,          // User code (kUserCodeSelector), DPL 3
    0x0020fb00  // User code
};

IdtEntry Idt[256] Aligned(8);

Tss TssBsp = {.ist1 = PanicStackBsp + 0x5fe};

void setKernelStack(void *top) { reinterpret_cast<Tss *>(currentPcb()->tss)->rsp0 = top; }
} // namespace desktop::kernel
