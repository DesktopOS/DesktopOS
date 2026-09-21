/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Stopping the virt board
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/boot.h>
#include <kernel/power.h>

namespace desktop::kernel {
namespace {
// The two PSCI functions that stop the machine. Unlike CPU_ON, whose identifier the devicetree
// names because it differs between the 32-bit and 64-bit calling conventions, these two are fixed
// by the specification and take no arguments.
constexpr uint32_t kPsciSystemOff = 0x84000008;
constexpr uint32_t kPsciSystemReset = 0x84000009;
} // namespace

void machinePowerOff() { boot::psciCall(kPsciSystemOff, 0, 0, 0); }

void machineReset() { boot::psciCall(kPsciSystemReset, 0, 0, 0); }
} // namespace desktop::kernel
