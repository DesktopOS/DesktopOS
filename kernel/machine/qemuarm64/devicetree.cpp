/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Devicetree
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"

namespace desktop::kernel::boot {
namespace {
constexpr uint32_t kFdtMagic = 0xd00dfeed;

// Sanity bounds on the header's own totalsize, used to reject a chance run of four bytes that
// happen to read as the magic.
//
// The upper bound is deliberately well clear of what is expected rather than snug against it. QEMU
// pads the virt board's tree out to a full megabyte and declares that padded figure as totalsize,
// so the "few tens of kilobytes" a devicetree actually needs is not the number this sees.
constexpr uint32_t kMinimumSize = sizeof(FdtHeader);
constexpr uint32_t kMaximumSize = 0x200000;

// Everything in a flattened devicetree is big-endian, whatever the machine is.
uint32_t readBigEndian(uint32_t value) { return __builtin_bswap32(value); }

const FdtHeader *validate(physaddr_t physical) {
  if (physical < kRamBase || physical >= kRamBase + kLargePageSize) {
    return nullptr;
  }

  auto header = static_cast<const FdtHeader *>(physicalToBootVirtual(physical));
  if (readBigEndian(header->magic) != kFdtMagic) {
    return nullptr;
  }

  auto size = readBigEndian(header->totalSize);
  if ((size < kMinimumSize) || (size > kMaximumSize)) {
    return nullptr;
  }

  return header;
}
} // namespace

// QEMU builds a devicetree for the virt board and places it in memory whatever kind of image it was
// given, but it only hands the address over when it booted through the Linux arm64 protocol. Given
// an ELF it takes the bare-metal path instead: it enters at e_entry with the registers cleared, so
// x0 is zero rather than the devicetree pointer the architecture's boot protocol would have put
// there.
//
// So x0 is used when it holds something, and otherwise the blob is looked for where QEMU leaves it,
// which is the base of RAM -- below the kernel, which is why the linker script does not load at
// 0x40000000. Both paths are validated the same way rather than trusted, because "the firmware
// probably put it here" is not a thing to build a memory map on.
const FdtHeader *findDevicetree(uintptr_t fromRegister) {
  if (auto header = validate(fromRegister)) {
    DbgPrintf("Devicetree at %p, %u bytes (from x0)", fromRegister,
              readBigEndian(header->totalSize));
    return header;
  }

  for (physaddr_t candidate = kRamBase; candidate < kRamBase + kPageSize * 16;
       candidate += kPageSize) {
    if (auto header = validate(candidate)) {
      DbgPrintf("Devicetree at %p, %u bytes (found below the kernel; x0 held %p)", candidate,
                readBigEndian(header->totalSize), fromRegister);
      return header;
    }
  }

  return nullptr;
}
} // namespace desktop::kernel::boot
