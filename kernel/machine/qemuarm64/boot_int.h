/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot and early initialization (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <arch/boot.h>
#include <cstring>
#include <desktop/types.h>
#include <kernel/boot.h>
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>

namespace desktop::kernel::boot {
// The virt board's memory map, so far as it is fixed. RAM always starts here, and the kernel is
// linked a couple of megabytes above it; everything else this machine has -- how much RAM, where
// the interrupt controller and the timer are -- comes out of the devicetree.
constexpr physaddr_t kRamBase = 0x40000000;

// The flattened devicetree header, which is all of the format this needs so far. Every field is
// big-endian regardless of the machine, so nothing here may be read without swapping.
struct FdtHeader {
  uint32_t magic;
  uint32_t totalSize;
  uint32_t structureOffset;
  uint32_t stringsOffset;
  uint32_t reservedMemoryOffset;
  uint32_t version;
  uint32_t lastCompatibleVersion;
  uint32_t bootPhysicalCpu;
  uint32_t stringsSize;
  uint32_t structureSize;
} Packed(4);

// Physical memory as start.S's block descriptors present it, which is the only way to reach it
// before the memory manager exists. Valid for the first gigabyte of RAM, which is where anything
// the firmware left behind is.
inline const void *physicalToBootVirtual(physaddr_t address) {
  return reinterpret_cast<const void *>(address + 0xffffffff80000000UL);
}

const FdtHeader *findDevicetree(uintptr_t fromRegister);
void startup(uintptr_t devicetree);
} // namespace desktop::kernel::boot
