/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The UEFI variables the PC's loader passes on
 *   Desktop Common Component
 **********************************************************/
#pragma once
#include <stdint.h>

namespace desktop {

// The kernel never calls the firmware's runtime services but to record a panic, so the loader reads
// the variables drivers need before ExitBootServices and leaves a copy in pages the kernel
// publishes as the Acpi service's second register window. See
// services/acpi/acpi.md#firmware-variables.
//
// The pages hold a header, then each variable: an entry, its name in ASCII without a terminator,
// its value, and zeroes to the next multiple of eight bytes.
inline constexpr uint32_t kFirmwareVariablesMagic = 0x52415646; // "FVAR"

struct FirmwareVariablesHeader {
  uint32_t magic;
  uint32_t count;

  // The header and every entry, in bytes.
  uint64_t size;
};
static_assert(sizeof(FirmwareVariablesHeader) == 16);

struct FirmwareVariableEntry {
  // The vendor GUID as the firmware stores it: the first three fields little-endian.
  uint8_t vendor[16];

  // EFI_VARIABLE_NON_VOLATILE and the rest, as GetVariable reported them.
  uint32_t attributes;
  uint32_t valueSize;
  uint16_t nameSize;
  uint16_t reserved[3];
};
static_assert(sizeof(FirmwareVariableEntry) == 32);

// Where the entry after one starts, relative to it.
inline constexpr uint64_t firmwareVariableStride(const FirmwareVariableEntry &entry) {
  return (sizeof(FirmwareVariableEntry) + entry.nameSize + uint64_t{entry.valueSize} + 7) &
         ~uint64_t{7};
}
} // namespace desktop
