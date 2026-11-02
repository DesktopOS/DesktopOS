/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The chipset's own registers
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// What the kernel reads and sets in the PC's chipset before user space starts: PCI configuration
// space through mechanism one, and the registers of AMD's FCH. See chipset.cpp.
namespace desktop::kernel::chipset {
// Configuration mechanism one: an address written to one port and a dword through the other. User
// space reaches configuration space through ECAM instead, so the two never interleave; these are
// used only before user space starts and while every other processor is stopped for a suspend.
uint32_t configRead(unsigned device, unsigned function, unsigned offset);
void configWrite(unsigned device, unsigned function, unsigned offset, uint32_t value);

// The FCH's ACPI MMIO block, a page mapped on the first call and kept, or null on a chipset other
// than AMD's FCH since Zen. Its power management registers start kFchPmOffset into it. Allocates,
// so call it at passive level.
volatile uint8_t *fchAcpiMmio();
inline constexpr size_t kFchPmOffset = 0x300;

// Reports why the machine last reset, where the chipset records it, and sets the chipset to keep
// memory powered through a restart. Runs once at boot, before the watchdog starts.
void initializeChipset();
} // namespace desktop::kernel::chipset
