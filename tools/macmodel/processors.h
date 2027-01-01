/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: processor speed and idle
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The registers that set each cluster's speed, and the one of each processor's that says what it
// does while it waits for an interrupt.
namespace desktop::macmodel {
bool isCluster(uint64_t address);
uint64_t readCluster(uint64_t address);
void writeCluster(uint64_t address, uint64_t value);

// CYC_OVRD of processor `number`, which is the one asking. Writing it says whether the processor's
// next wait is to come here.
uint64_t readWaitMode(uint64_t number);
void writeWaitMode(uint64_t number, uint64_t value);

// Waits for an interrupt as a processor without power does: it loses what is in its general
// registers, and in its floating point ones too, which nothing says it keeps.
void waitWithoutPower(uint64_t *registers);
} // namespace desktop::macmodel
