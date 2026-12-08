/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The firmware's boot variables
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/system.h>
#include <kernel/boot_variables.h>

// The virt board starts the kernel itself, with no firmware to keep variables.
namespace desktop::kernel {

SystemCallError machineBootVariableRead(BootVariable, uint16_t, void *, size_t &) {
  return SystemCallError::kNoCall;
}

SystemCallError machineBootVariableWrite(BootVariable, uint16_t, const void *, size_t) {
  return SystemCallError::kNoCall;
}
} // namespace desktop::kernel
