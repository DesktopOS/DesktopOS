/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Firmware handoff
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/framebuffer.h>
#include <stdint.h>

// What the EFI loader in kernel/machine/pc/efi/ hands the kernel, and the only channel between
// them. Compiled twice from different toolchains -- once for x86_64-unknown-windows-msvc as part
// of the loader and once for the kernel's freestanding ELF target -- so nothing here may depend on
// anything but fixed-width integers and the shared framebuffer layout.
//
// See kernel/boot.md for what the loader guarantees about each field.
namespace desktop::kernel::boot {

// "DTOP", little endian.
constexpr uint32_t kBootInfoMagic = 0x504f5444;

// Incremented when a field's meaning changes. Appending is not a version change: `size` says how
// much of the structure the loader filled in, so a kernel built against a longer definition can
// tell what it was given. Resizing either array is a change, because everything after it moves.
//
// A mismatch is a panic in the kernel, which is the point: a boot disk carries the loader and the
// kernel as two files, and refreshing one without the other is an ordinary mistake to make.
constexpr uint32_t kBootInfoVersion = 3;

// As many ranges as kernel/include/kernel/boot.h will accept, which is what bounds both arrays
// below. Spelled out rather than included for the reason above.
//
// 192 rather than 64 because a real UEFI memory map is nothing like QEMU's. OVMF produces eight
// or nine usable runs on an empty machine; firmware that has driven real devices interleaves
// conventional memory with reserved, ACPI and runtime regions and produces many times that. The
// cost is the size of this structure, which the loader allocates and the kernel copies once.
constexpr uint32_t kBootInfoMaxRanges = 192;

// The command line, bounded by what kernel/kernel/commandline.cpp will store.
constexpr uint32_t kBootInfoCommandLine = 512;

// Where an application processor starts. It comes out of INIT-SIPI in real mode and can only be
// sent somewhere it can address, so the trampoline is below one megabyte at an address
// kernel/arch/x86_64/startup.S is assembled to run at and kernel/arch/x86_64/boot_tables.cpp
// reserves.
//
// Here because the loader has to claim these pages before it leaves boot services. Firmware is
// free to describe low memory as reserved, and a page the memory map does not call usable is a
// page the database does not hold -- which is a panic when boot then tries to reserve it, long
// before there is any way to say so on a machine with no debug port.
constexpr uint64_t kApTrampolineBase = 0x8000;
constexpr uint64_t kApTrampolinePages = 2;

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

  // The firmware's active scanout, retained after ExitBootServices. Zero base means absent.
  uint64_t framebufferBase;
  uint64_t framebufferSize;
  FramebufferLayout framebuffer;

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

  // Optional tail, available only when size covers it. The loader credits a complete seed only
  // after EFI_RNG_PROTOCOL succeeds. The kernel erases both copies after transferring it.
  uint64_t randomSeedStatus;
  uint32_t randomSeedSize;
  uint8_t randomSeed[32];
};
} // namespace desktop::kernel::boot
