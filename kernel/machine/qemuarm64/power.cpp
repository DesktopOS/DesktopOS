/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Stopping the virt board, and naming its processors
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/boot.h>
#include <kernel/idle.h>
#include <kernel/power.h>

namespace desktop::kernel {
namespace {
// The two PSCI functions that stop the machine. Unlike CPU_ON, whose identifier the devicetree
// names because it differs between the 32-bit and 64-bit calling conventions, these two are fixed
// by the specification and take no arguments.
constexpr uint32_t kPsciSystemOff = 0x84000008;
constexpr uint32_t kPsciSystemReset = 0x84000009;
} // namespace

// The devicetree numbers processors by MPIDR, and no service passes idle states for them.
SystemCallError machineProcessorNumber(uint32_t, unsigned &) { return SystemCallError::kNoCall; }

void machinePowerOff() { boot::psciCall(kPsciSystemOff, 0, 0, 0); }

void machineReset() { boot::psciCall(kPsciSystemReset, 0, 0, 0); }

void machinePanicReset() { machineReset(); }

// The virt board has no watchdog the kernel drives.
const char *machineWatchdogStart(unsigned, bool &fired) {
  fired = false;
  return nullptr;
}

void machineWatchdogPet() {}

// Nothing on the board survives a reset for the kernel to keep a record in.
void machineRecordPanic(PanicKind, unsigned, bool) {}
void machineWatchdogStop() {}

// The virt board has no ACPI sleep registers, and QEMU's PSCI has no SYSTEM_SUSPEND.
SystemCallError machineSuspend(uint32_t, uint32_t) { return SystemCallError::kNoCall; }

SystemCallError machineSuspendToIdle(const uint32_t *, size_t, SystemIdleWake &) {
  return SystemCallError::kNoCall;
}
} // namespace desktop::kernel
