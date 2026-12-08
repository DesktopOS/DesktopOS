/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Firmware handoff
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/framebuffer.h>
#include <stdint.h>

// The structure the EFI loader in kernel/machine/pc/efi/ passes to the kernel, and their only
// channel. Compiled by two toolchains (as part of the loader for x86_64-unknown-windows-msvc, and
// for the kernel's freestanding ELF target), so it may only use fixed-width integers and the shared
// framebuffer layout.
//
// See kernel/boot.md for what the loader guarantees about each field.
namespace desktop::kernel::boot {

// "DTOP", little endian.
constexpr uint32_t kBootInfoMagic = 0x504f5444;

// Incremented when a field's meaning changes. Appending fields is not a version change: `size` says
// how much the loader filled in, so a kernel built against a longer definition can tell. Resizing
// either array is a change, since everything after it moves.
//
// A mismatch panics the kernel. The boot disk holds the loader and kernel as two files, and
// updating one without the other is an easy mistake.
constexpr uint32_t kBootInfoVersion = 3;

// Maximum ranges, matching kernel/include/kernel/boot.h, bounding both arrays below. Spelled out
// rather than included for the reason above.
//
// 192 rather than 64 because real UEFI memory maps are much more fragmented than QEMU's. OVMF
// produces eight or nine usable runs, while firmware that has used real devices interleaves
// conventional memory with reserved, ACPI and runtime regions. The cost is this structure's size,
// which the loader allocates and the kernel copies once.
constexpr uint32_t kBootInfoMaxRanges = 192;

// The command line, bounded by what kernel/kernel/commandline.cpp will store.
constexpr uint32_t kBootInfoCommandLine = 512;

// The most disk images the loader places in memory. Two are expected, the system and data volumes;
// see kernel/boot.md.
constexpr uint32_t kBootInfoMaxRamDisks = 4;

// A RAM disk file may be an image with its trailing zeros removed, followed by this trailer naming
// the image's full size. The loader restores the zeros, so a volume that is mostly empty space is
// not carried across the network. Written by tools/mkramdisk.py.
constexpr char kRamDiskTrailerMagic[8] = {'D', 'T', 'O', 'P', 'R', 'A', 'M', 'D'};

struct RamDiskTrailer {
  char magic[8];
  uint64_t diskSize;
};

// The memory the kernel keeps its log in, which the loader reserves at the same physical address
// on every boot it can, so the text a boot wrote is still there after a warm reset. The kernel
// decides what the pages hold; the loader only finds them. A megabyte of text and a page for the
// kernel's own record of it. See kernel/boot.md#the-kept-log.
constexpr uint64_t kKeptLogSize = 0x101000;

// Room for the loader's directory in BootInfo::bootDirectory, terminator included.
constexpr uint32_t kBootInfoDirectory = 64;

// The firmware variables a panic writes the end of the log to, named DesktopPanic00 and on under
// the loader's vendor GUID, each at most kPanicChunkBytes. 00 holds the newest text, so a variable
// store that fills part way keeps the panic's report. See kernel/watchdog.md#the-panics-text.
constexpr unsigned kPanicChunks = 16;
constexpr uint64_t kPanicChunkBytes = 1024;

// The most runs of the firmware's runtime services' memory the loader lists. Firmware groups their
// allocations, so a handful is usual; a map with more than this leaves a panic without its text
// rather than anything a program could change in reach of it.
constexpr uint32_t kBootInfoMaxRuntimeRanges = 64;

// BootInfo::bootTriesLeft when the loader's directory holds no boot counter.
constexpr uint32_t kBootUncounted = ~uint32_t{0};

// BootInfo::bootFlags: this loader was started by the one sysinstall installed after it, whose
// boots ran out. See kernel/boot.md#falling-back.
constexpr uint32_t kBootFellBack = 1;

// Where application processors start. INIT-SIPI starts them in real mode, which can only address
// the first megabyte, so the trampoline is below 1 MB at the address kernel/arch/x86_64/startup.S
// is assembled for and kernel/arch/x86_64/boot_tables.cpp reserves.
//
// Defined here because the loader must claim these pages before exiting boot services. Firmware may
// describe low memory as reserved, and a page the memory map does not report as usable is not in
// the page database, so reserving it would panic, before anything can report the panic on a machine
// with no debug port.
constexpr uint64_t kApTrampolineBase = 0x8000;
constexpr uint64_t kApTrampolinePages = 2;

// Same layout as boot::MemoryRange, which main.cpp checks with static_assert.
struct BootRange {
  uint64_t start;
  uint64_t size;
};

struct BootInfo {
  uint32_t magic;
  uint32_t version;

  // Bytes the loader wrote: its sizeof, not the reader's.
  uint32_t size;

  // Number of meaningful entries in each array below.
  uint32_t rangeCount;
  uint32_t reservedCount;
  uint32_t reserved0;

  // The boot archive's location. Its size is not page aligned, but the pages holding it belong to
  // it: the kernel keeps them as a pageset rather than freeing them.
  uint64_t archiveBase;
  uint64_t archiveSize;

  // The ACPI 2.0 RSDP, from the EFI configuration table. Zero if the firmware published none, which
  // is a boot failure on this machine.
  uint64_t acpiRsdp;

  // The firmware's active scanout, retained after ExitBootServices. Zero base means absent.
  uint64_t framebufferBase;
  uint64_t framebufferSize;
  FramebufferLayout framebuffer;

  // Usable memory, coalesced and ascending. Includes what the loader allocated, which `reserved`
  // lists; this matches the devicetree split between /memory and the reservation block.
  BootRange ranges[kBootInfoMaxRanges];

  // Loader allocations the kernel must not hand out. The kernel image, boot archive and RAM disks
  // are not listed: the kernel reserves those from its program headers, `archiveBase` and
  // `ramDisks`.
  BootRange reserved[kBootInfoMaxRanges];

  // NUL-terminated; empty if the boot medium has no command line.
  char commandLine[kBootInfoCommandLine];

  // Optional tail, available only when size covers it. The loader credits a complete seed only
  // after EFI_RNG_PROTOCOL succeeds. The kernel erases both copies after transferring it.
  uint64_t randomSeedStatus;
  uint32_t randomSeedSize;
  uint8_t randomSeed[32];

  // Optional tail. Disk images the loader placed in memory, each a whole disk of 512-byte blocks.
  // The kernel reserves their pages and publishes each as a firmware:ramdisk device; see
  // drivers/ramdisk.
  uint32_t ramDiskCount;
  uint32_t reserved1;
  BootRange ramDisks[kBootInfoMaxRamDisks];

  // Optional tail. The kept log's pages, kKeptLogSize long, or zero if the loader could reserve
  // none. They hold what the last boot to use them wrote, which the kernel takes before writing its
  // own. The kernel reserves them, like the RAM disks.
  uint64_t keptLogBase;
  uint64_t keptLogSize;

  // Optional tail. Where the loader was read from: the unique GUID of its GPT partition, as the
  // entry stores it, and its directory there with '/' separators, such as "/EFI/DesktopOS",
  // NUL-terminated. Both zero for a network boot. `bootTriesLeft` is the boots the build has left
  // before the loader gives up on it, or kBootUncounted; `bootFlags` holds kBootFellBack.
  uint8_t bootPartition[16];
  char bootDirectory[kBootInfoDirectory];
  uint32_t bootTriesLeft;
  uint32_t bootFlags;

  // Optional tail. The firmware's runtime services table, at its physical address, which the kernel
  // calls for the firmware's boot entries, and a panic to keep the end of the log; zero if the
  // firmware gave none. And the text the last boot's
  // panic kept that way, oldest byte first, in loader pages `reserved` lists; zero if there was
  // none.
  uint64_t runtimeServices;
  uint64_t panicTextBase;
  uint64_t panicTextSize;

  // Optional tail. The runtime services' memory, their code and data as the memory map types them,
  // coalesced and ascending, which the kernel refuses physical pagesets over, since it runs that
  // code with every address mapped. `runtimeContained` is 1 when the list is whole and holds
  // `runtimeServices` and its GetVariable and SetVariable, and 0 otherwise, when the kernel calls
  // nothing.
  uint32_t runtimeRangeCount;
  uint32_t runtimeContained;
  BootRange runtimeRanges[kBootInfoMaxRuntimeRanges];

  // Optional tail. The firmware variables drivers read, in the layout
  // common-include/desktop/firmware_variables.h gives, in loader pages the kernel publishes as a
  // device window and never frees; zero if none were found.
  uint64_t firmwareVariablesBase;
  uint64_t firmwareVariablesSize;
};
} // namespace desktop::kernel::boot
