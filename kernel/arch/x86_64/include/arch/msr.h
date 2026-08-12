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
// The base of fs in long mode, where the segment descriptor's own base is ignored. It belongs to
// user space: the kernel reaches its per-processor block through gs, and this is what a thread's
// C library keeps its thread control block at. Set per thread by Thread::setThreadPointer.
constexpr uint32_t kIA32FsBase = 0xc0000100;

uint64_t readMsr(uint32_t reg);
void writeMsr(uint32_t reg, uint64_t value);
} // namespace desktop::kernel
