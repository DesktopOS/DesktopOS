/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Idle states
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {

// Gives processor `number` the states it may idle in, as systemIdleStates describes them. Validates
// the table against what this processor can do. Architecture-specific: aarch64 returns kNoCall.
SystemCallError setIdleStates(unsigned number, const IdleState *states, size_t count);

// The kernel's number for the processor the firmware calls `firmwareId`: on a PC, the processor ID
// or UID in its MADT entry. Board-specific. Returns kNoCall on a board whose firmware does not
// number processors, and kNotFound for one the kernel did not start.
SystemCallError machineProcessorNumber(uint32_t firmwareId, unsigned &number);
} // namespace desktop::kernel
