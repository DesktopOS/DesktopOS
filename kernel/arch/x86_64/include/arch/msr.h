/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Model specific registers
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>

namespace desktop::kernel {
// The page attribute table: eight bytes, each the caching behavior selected by an entry's PAT, PCD
// and PWT bits. An architectural MSR, so its number is in the low range, not with the 0xc00000xx
// registers.
constexpr uint32_t kIA32Pat = 0x277;

// The fs base in long mode (the descriptor's base is ignored). Belongs to user space: the kernel
// uses gs for its per-processor block, and the C library keeps its thread control block at fs. Set
// per thread by Thread::setThreadPointer.
constexpr uint32_t kIA32FsBase = 0xc0000100;

// System call configuration for syscall and sysretq. STAR holds the two selector bases (kernel cs
// in bits 47:32, sysretq's base in bits 63:48), LSTAR the syscall target, and FMASK the flags
// cleared on entry. EFER.SCE, which enables them, is set in boot.S and startup.S.
constexpr uint32_t kIA32Star = 0xc0000081;
constexpr uint32_t kIA32Lstar = 0xc0000082;
constexpr uint32_t kIA32Fmask = 0xc0000084;

// Flags syscall clears. IF lets the entry stub reach a kernel stack without interruption; TF keeps
// a user single-step from stepping into the kernel; DF, AC, NT, RF and IOPL are cleared so the
// kernel starts from a state user mode did not choose.
constexpr uint64_t kSystemCallFlagMask =
    0x100 | 0x200 | 0x400 | 0x3000 | 0x4000 | 0x10000 | 0x40000;

uint64_t readMsr(uint32_t reg);
void writeMsr(uint32_t reg, uint64_t value);

// Reads `reg` into `value`, or returns false if the processor faulted because it has no such
// register. For registers CPUID cannot vouch for, such as Intel's RAPL counters: a read of a
// missing register raises a general protection exception, which generalProtectionHandler resumes
// from here (recoverMsrRead) and nowhere else.
bool readMsrSafe(uint32_t reg, uint64_t &value);

struct TrapFrame;

// Whether `frame` is a fault in readMsrSafe's read, which it then resumes to report the failure.
bool recoverMsrRead(TrapFrame *frame);

// Checks that readMsrSafe reads a register that exists and recovers from one that does not. Debug
// builds, on the boot processor.
void msrSelfTest();
} // namespace desktop::kernel
