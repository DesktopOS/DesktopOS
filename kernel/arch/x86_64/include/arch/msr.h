/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Model specific registers
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>

namespace desktop::kernel {
// The page attribute table: eight bytes, each naming the caching behaviour a page table entry
// selects through its PAT, PCD and PWT bits. It is architectural rather than extended, so its
// number is in the low range and not beside the 0xc00000xx registers below.
constexpr uint32_t kIA32Pat = 0x277;

// The base of fs in long mode, where the segment descriptor's own base is ignored. It belongs to
// user space: the kernel reaches its per-processor block through gs, and this is what a thread's
// C library keeps its thread control block at. Set per thread by Thread::setThreadPointer.
constexpr uint32_t kIA32FsBase = 0xc0000100;

// What the syscall and sysretq instructions read, which is the whole of how a system call is
// configured. Star holds the two selector bases -- kernel cs in bits 47:32 and the base sysretq
// counts from in bits 63:48 -- lstar the address syscall jumps to, and fmask the flags it clears
// on the way in. EFER.SCE, which enables all three, is set in boot.S and startup.S.
constexpr uint32_t kIA32Star = 0xc0000081;
constexpr uint32_t kIA32Lstar = 0xc0000082;
constexpr uint32_t kIA32Fmask = 0xc0000084;

// The flags syscall clears. The interrupt flag is what lets the entry stub reach a kernel stack
// without being interrupted part way; the trap flag stops a user single step from stepping into
// the kernel; and the direction flag, alignment check, nested task, resume and I/O privilege
// fields are cleared so that the kernel starts from a state user mode did not choose.
constexpr uint64_t kSystemCallFlagMask =
    0x100 | 0x200 | 0x400 | 0x3000 | 0x4000 | 0x10000 | 0x40000;

uint64_t readMsr(uint32_t reg);
void writeMsr(uint32_t reg, uint64_t value);
} // namespace desktop::kernel
