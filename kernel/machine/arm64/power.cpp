/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Stopping the machine, and naming its processors
 *   Desktop Kernel Core Component
 **********************************************************/
#include "watchdog.h"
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

// A Mac has no PSCI, and its power is behind a controller the kernel does not drive.
void machinePowerOff() {
  machineWatchdogStop();
  if (boot::hasPsci()) {
    boot::psciCall(kPsciSystemOff, 0, 0, 0);
  }
}

void machineReset() { machinePanicReset(); }

void machinePanicReset() {
  if (boot::hasPsci()) {
    boot::psciCall(kPsciSystemReset, 0, 0, 0);
  }
  resetThroughWatchdog();
}

// Nothing on these boards is known to survive a reset for the kernel to keep a record in.
void machineRecordPanic(PanicKind, unsigned, bool) {}

// These boards have no ACPI sleep registers, and QEMU's PSCI has no SYSTEM_SUSPEND.
SystemCallError machineSuspend(uint32_t, uint32_t) { return SystemCallError::kNoCall; }

SystemCallError machineSuspendToIdle(const uint32_t *, size_t, SystemIdleWake &) {
  return SystemCallError::kNoCall;
}
} // namespace desktop::kernel
