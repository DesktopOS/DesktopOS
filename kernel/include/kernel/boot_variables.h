/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The firmware's boot variables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>

namespace desktop {
enum class BootVariable : uint32_t;
}

namespace desktop::kernel {

// Reads and writes the firmware's boot variables, implemented under kernel/machine. What each
// returns is what bootVariableRead and bootVariableWrite do (base/system/system.h), which have
// checked the caller's rights, the variable, its number and its size. `data` is kernel memory.
SystemCallError machineBootVariableRead(BootVariable variable, uint16_t number, void *data,
                                        size_t &size);
SystemCallError machineBootVariableWrite(BootVariable variable, uint16_t number, const void *data,
                                         size_t size);
} // namespace desktop::kernel
