/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Descriptor table support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/descriptor.h>
#include <cstring>
#include <kernel/kernel.h>
#include <kernel/memory.h>

namespace desktop::kernel {

alignas(kPageSize) uintptr_t PanicStackBsp[0x600];

// The TSS limit covers the I/O permission bitmap, not just the 104-byte header, since the processor
// treats a bitmap base at or past the limit as no bitmap.
//
// The order is required. syscall loads ss from the descriptor eight bytes after the kernel cs STAR
// names, and sysretq loads user ss and cs from eight and sixteen bytes after the selector it names.
// So kernel data must follow kernel code, and user data then user code must follow the 32-bit user
// code descriptor, which is never loaded and only serves as sysretq's base.
//
// startProcessor patches the TSS descriptor by index, and boot.S and startup.S use the kernel
// selectors numerically, so the TSS must not move either.
alignas(16) uint32_t GdtBsp[18] = {
    0,          0,
    0,          // Kernel code (kKernelCodeSelector)
    0x00209b00, // Kernel code
    0xffff,     // Kernel data (kKernelDataSelector)
    0xcf9300,   // Kernel data
    0xffff,     // Kernel 32-bit code (0x18)
    0xcf9a00,   // Kernel 32-bit code
    kTssLimit,  // TSS (kTssSelector); startup.S writes TssBsp's address in
    0x00008900, // TSS
    0,          // TSS
    0,          // TSS
    0xffff,     // User 32-bit code (kUserCode32Selector), DPL 3
    0x00cffa00, // User 32-bit code
    0xffff,     // User data (kUserDataSelector), DPL 3
    0x00cff300, // User data
    0,          // User code (kUserCodeSelector), DPL 3
    0x0020fb00  // User code
};

alignas(8) IdtEntry Idt[256];

Tss TssBsp = {.ist1 = PanicStackBsp + 0x5fe};

// Both, because the two entry paths from ring three read different ones: interrupts and exceptions
// have the processor load rsp0 from the TSS, while the system call entry stub reads the control
// block itself.
void setKernelStack(void *top) {
  reinterpret_cast<Tss *>(currentPcb()->tss)->rsp0 = top;
  currentPcb()->kernelStack = top;
}

void reloadTaskRegister() {
  GdtRegister gdtr;
  asm volatile("sgdt %0" : "=m"(gdtr));
  auto *gdt = reinterpret_cast<uint32_t *>(gdtr.base);
  gdt[kTssDescriptorHigh] &= ~kTssDescriptorBusy;
  asm volatile("ltr %w0" ::"r"(kTssSelector) : "memory");
  currentPcb()->taskLimitCut = false;
}

void initializeIoMap(Tss &tss) {
  memset(tss.ioMap, 0xff, sizeof(tss.ioMap));
  tss.ioMapTerminator = 0xff;
  tss.ioMapAddress = offsetof(Tss, ioMap);
}

namespace {
// A clear bit permits the port, so `allow` clears bits.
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

// Closes the previous process's ports and opens the next's, without comparing. The lists are a few
// entries each, and the common case (neither process holds ports) is two loads and a return.
void setIoPortPermissions(Process *process) {
  auto block = currentPcb();
  auto wanted = process ? process->ioPortRangeCount() : 0u;

  if (!wanted && !block->ioPortRangeCount) {
    return;
  }
  if (wanted && block->taskLimitCut) {
    reloadTaskRegister();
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
