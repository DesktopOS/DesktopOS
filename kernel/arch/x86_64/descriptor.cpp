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

// The order is not a preference. syscall loads ss from the descriptor eight bytes past the one
// star names for kernel cs, and sysretq takes user ss and cs from eight and sixteen bytes past the
// one it names for the return -- so kernel data has to follow kernel code, and user data and user
// code have to follow the 32-bit user code descriptor in that order. Nothing ever loads the 32-bit
// one; it exists to be the base sysretq counts from.
//
// The application processor startup path patches the TSS descriptor by index (see startProcessor),
// and boot.S and startup.S name the kernel selectors numerically, so the TSS may not move either.
uint32_t GdtBsp[18] Aligned(16) = {
    0,          0,
    0,          // Kernel code (kKernelCodeSelector)
    0x00209b00, // Kernel code
    0xffff,     // Kernel data (kKernelDataSelector)
    0xcf9300,   // Kernel data
    0xffff,     // Kernel 32-bit code (0x18)
    0xcf9a00,   // Kernel 32-bit code
    0x67,       // TSS (kTssSelector)
    0x80008900, // TSS
    0xffffffff, // TSS
    0,          // TSS
    0xffff,     // User 32-bit code (kUserCode32Selector), DPL 3
    0x00cffa00, // User 32-bit code
    0xffff,     // User data (kUserDataSelector), DPL 3
    0x00cff300, // User data
    0,          // User code (kUserCodeSelector), DPL 3
    0x0020fb00  // User code
};

IdtEntry Idt[256] Aligned(8);

Tss TssBsp = {.ist1 = PanicStackBsp + 0x5fe};

// Both, because the two ways into the kernel from ring three read different ones. An interrupt or
// an exception has the processor load rsp0 out of the task state segment; the system call entry
// stub has nothing loaded for it and reads the control block itself.
void setKernelStack(void *top) {
  reinterpret_cast<Tss *>(currentPcb()->tss)->rsp0 = top;
  currentPcb()->kernelStack = top;
}
} // namespace desktop::kernel
