/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   I/O address space
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>

// The x86 I/O address space, from arch/x86_64/port.S. Nothing to do with <kernel/port.h>, which is
// the kernel object processes pass messages through.
namespace desktop::kernel {
uint8_t readPort8(uint16_t port);
uint16_t readPort16(uint16_t port);
uint32_t readPort32(uint16_t port);
void writePort8(uint16_t port, uint8_t val);
void writePort16(uint16_t port, uint16_t val);
void writePort32(uint16_t port, uint32_t val);
} // namespace desktop::kernel
