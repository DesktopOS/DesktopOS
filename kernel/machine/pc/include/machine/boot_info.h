/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Firmware handoff
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <stdint.h>

// What the EFI loader in kernel/machine/pc/efi/ hands the kernel, and the only channel between
// them. Compiled twice from different toolchains -- once for x86_64-unknown-windows-msvc as part
// of the loader and once for the kernel's freestanding ELF target -- so nothing here may depend on
// a project header or on anything but fixed-width integers.
//
// See kernel/boot.md for what the loader guarantees about each field.
namespace desktop::kernel::boot {

// "DTOP", little endian.
constexpr uint32_t kBootInfoMagic = 0x504f5444;

// Incremented when a field's meaning changes. Appending is not a version change: `size` says how
// much of the structure the loader filled in, so a kernel built against a longer definition can
// tell what it was given.
constexpr uint32_t kBootInfoVersion = 1;

// As many ranges as kernel/include/kernel/boot.h will accept, which is what bounds both arrays
// below. Spelled out rather than included for the reason above.
constexpr uint32_t kBootInfoMaxRanges = 64;

// The command line, bounded by what kernel/kernel/commandline.cpp will store.
constexpr uint32_t kBootInfoCommandLine = 512;

// Laid out to match boot::MemoryRange, which main.cpp static_asserts.
struct BootRange {
  uint64_t start;
  uint64_t size;
};

struct BootInfo {
  uint32_t magic;
  uint32_t version;

  // How many bytes the loader wrote, which is its sizeof rather than the reader's.
  uint32_t size;

  // How many entries of each array below are meaningful.
  uint32_t rangeCount;
  uint32_t reservedCount;
  uint32_t reserved0;

  // The boot archive, where the loader placed it. Not page aligned in size, but the pages holding
  // it belong to it: the kernel keeps them as a pageset rather than freeing them.
  uint64_t archiveBase;
  uint64_t archiveSize;

  // The ACPI 2.0 root system description pointer, out of the EFI configuration table. Zero if the
  // firmware published none, which on this machine is a failure rather than a configuration.
  uint64_t acpiRsdp;

  // The framebuffer the firmware left running, if it had a Graphics Output Protocol. Nothing
  // consumes this yet -- the display is a user-space driver over virtio-gpu -- but it is what a
  // real machine's console will have to be built out of, and a field added later would cost a
  // version. `framebufferBase` is zero when there is no framebuffer.
  uint64_t framebufferBase;
  uint64_t framebufferSize;
  uint32_t framebufferWidth;
  uint32_t framebufferHeight;

  // Bytes per scan line, which is not width times four: a mode may be padded.
  uint32_t framebufferPitch;

  // The EFI_GRAPHICS_PIXEL_FORMAT the mode was in, carried through unaltered.
  uint32_t framebufferFormat;

  // Memory the kernel may use, coalesced and ascending. This includes what the loader itself
  // allocated, which `reserved` then names -- the same division the devicetree machine makes
  // between /memory and the reservation block.
  BootRange ranges[kBootInfoMaxRanges];

  // What the loader allocated that the kernel must not hand out. The kernel image and the boot
  // archive are deliberately absent: the kernel marks those from its own program headers and from
  // `archiveBase` above, and marking a page twice is a panic.
  BootRange reserved[kBootInfoMaxRanges];

  // Null terminated, and empty if the boot medium carried no command line.
  char commandLine[kBootInfoCommandLine];
};
} // namespace desktop::kernel::boot
