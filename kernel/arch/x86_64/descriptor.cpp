/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Descriptor table support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/descriptor.h>
#include <cstring>
#include <kernel/kernel.h>
#include <kernel/memory.h>

namespace desktop::kernel {

uintptr_t PanicStackBsp[0x600] Aligned(kPageSize);

// The TSS limit is not the segment's 104-byte header: it reaches the end of the I/O permission
// bitmap, because the processor reads a base at or past the limit as no bitmap at all.
//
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
    kTssLimit,  // TSS (kTssSelector)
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

void initializeIoMap(Tss &tss) {
  memset(tss.ioMap, 0xff, sizeof(tss.ioMap));
  tss.ioMapTerminator = 0xff;
  tss.ioMapAddress = offsetof(Tss, ioMap);
}

namespace {
// A clear bit permits the port, which is why this reads backwards from what it is called with.
void openPorts(Tss &tss, const IoPortRange &range, bool allow) {
  auto last = uint64_t{range.base} + range.count;
  for (auto port = uint64_t{range.base}; (port < last) && (port < kIoPortCount); ++port) {
    auto bit = static_cast<uint8_t>(1u << (port % 8));
    if (allow) {
      tss.ioMap[port / 8] &= static_cast<uint8_t>(~bit);
    } else {
      tss.ioMap[port / 8] |= bit;
    }
  }
}
} // namespace

// Closed first and then opened, rather than compared against what is already there. The two lists
// are a handful of entries and the ports in them a handful of bits, and the common case -- neither
// the outgoing process nor the incoming one holds any -- is two loads and a return.
void setIoPortPermissions(Process *process) {
  auto block = currentPcb();
  auto wanted = process ? process->ioPortRangeCount() : 0u;

  if (!wanted && !block->ioPortRangeCount) {
    return;
  }

  auto &tss = *static_cast<Tss *>(block->tss);
  for (unsigned i = 0; i < block->ioPortRangeCount; ++i) {
    openPorts(tss, block->ioPortRanges[i], false);
  }

  for (unsigned i = 0; i < wanted; ++i) {
    block->ioPortRanges[i] = process->ioPortRange(i);
    openPorts(tss, block->ioPortRanges[i], true);
  }

  block->ioPortRangeCount = wanted;
}
} // namespace desktop::kernel
