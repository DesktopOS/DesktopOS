/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Calling the firmware's runtime services
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>
#include <kernel/memory.h>

// The UEFI runtime services, which the kernel calls for the firmware's boot entries and for a
// panic's text. See runtime_services.cpp and kernel/boot.md#runtime-services.
namespace desktop::kernel::runtimeservices {
struct Guid {
  uint32_t data1;
  uint16_t data2;
  uint16_t data3;
  uint8_t data4[8];
};

// Kept across a restart, and reachable both before ExitBootServices and after it.
constexpr uint32_t kNonVolatile = 1 | 2 | 4;

using GetVariable = uint64_t(__attribute__((ms_abi)) *)(const char16_t *name, const Guid *vendor,
                                                        uint32_t *attributes, uint64_t *size,
                                                        void *data);
using SetVariable = uint64_t(__attribute__((ms_abi)) *)(const char16_t *name, const Guid *vendor,
                                                        uint32_t attributes, uint64_t size,
                                                        const void *data);

// The firmware's table, at its physical address, which only the tables prepare builds map.
struct Services {
  uint64_t signature;
  uint32_t revision;
  uint32_t headerSize;
  uint32_t crc32;
  uint32_t reserved;
  void *getTime;
  void *setTime;
  void *getWakeupTime;
  void *setWakeupTime;
  void *setVirtualAddressMap;
  void *convertPointer;
  GetVariable getVariable;
  void *getNextVariableName;
  SetVariable setVariable;
};

// Builds the tables the firmware is called through, given the runtime services table's physical
// address from the loader. Once, after the page database exists. Until then, and on a machine where
// it finds it cannot, the calls below return kNoCall and loadForPanic null.
void prepare(physaddr_t runtime);

// Reads a variable into `data`, which holds `size` bytes, and sets `size` to the variable's size.
// Returns kNotFound without one, and kBufferTooSmall with the size it needs. At passive level, and
// `data` in kernel memory.
SystemCallError getVariable(const char16_t *name, const Guid &vendor, void *data, size_t &size);

// Writes a variable that lasts across a restart, or deletes it when `size` is zero. Returns
// kNoMemory when the firmware's store is full, and kAccessDenied when the firmware refuses.
SystemCallError setVariable(const char16_t *name, const Guid &vendor, const void *data,
                            size_t size);

// Loads the tables for good, for a panic that has stopped the other processors, and returns the
// firmware's table. Null when there is none to call, or when the panic came during a call, since
// the firmware allows no second one until the first returns.
const Services *loadForPanic();
} // namespace desktop::kernel::runtimeservices
