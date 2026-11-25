/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A panic's text in firmware variables
 *   Desktop Kernel Core Component
 **********************************************************/
#include "panic_variables.h"

#include <cstdint>
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/memory.h>
#include <kernel/pageset.h>
#include <kernel/processor.h>
#include <machine/boot_info.h>

// A machine whose memory does not survive a reset has nothing in its kept log afterwards, and one
// whose display a driver has taken shows nothing a panic draws. On the EliteBook 745 G6 both are
// true, which left only the panic record. So a panic, once it has stopped the other processors and
// written that record, also writes the end of the log, which its report ends, into firmware
// variables through the runtime services' SetVariable. The next boot's loader reads them back and
// deletes them. See kernel/watchdog.md#the-panics-text.
//
// The kernel never calls SetVirtualAddressMap, so the runtime services run in physical mode, and
// reach their code, data and devices at addresses equal to the physical ones. Boot builds tables
// that map the low 4 GB that way, with 4 KB pages over the first 2 MB, whose fixed-range MTRRs give
// its parts different memory types, and 2 MB pages above, and beyond 4 GB with 1 GB pages where the
// processor has them. Every entry selects PAT entry 0, write-back, so the memory types are the
// firmware's MTRRs', as they were when the firmware ran. A panic copies the kernel's half of the
// tables it was using into them, loads them, and calls the firmware on a stack of its own, since
// the one it panicked on may have little left.
namespace desktop::kernel::panicvariables {
namespace {

using boot::kPanicChunkBytes;
using boot::kPanicChunks;

struct Guid {
  uint32_t data1;
  uint16_t data2;
  uint16_t data3;
  uint8_t data4[8];
};

// The loader's vendor GUID, kDesktopVariables in efi/efi.h, which the PE build has to itself.
constexpr Guid kDesktopVariables{
    0x6a3f5e2c, 0x9b1d, 0x4f0e, {0x8c, 0x47, 0x2d, 0x5e, 0x91, 0xa0, 0x3b, 0x7c}};

// Non-volatile, and reachable both before ExitBootServices, where the loader reads them, and at
// runtime, where a panic writes them.
constexpr uint32_t kAttributes = 1 | 2 | 4;

// "RUNTSERV", the runtime services table's signature.
constexpr uint64_t kRuntimeSignature = 0x56524553544e5552;

using SetVariable = uint64_t(__attribute__((ms_abi)) *)(const char16_t *name, const Guid *vendor,
                                                        uint32_t attributes, uint64_t size,
                                                        const void *data);

struct RuntimeServices {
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
  void *getVariable;
  void *getNextVariableName;
  SetVariable setVariable;
};

constexpr uint64_t kPresent = 1;
constexpr uint64_t kWritable = 2;
constexpr uint64_t kLarge = 0x80;
constexpr uint64_t kAddressMask = 0x000ffffffffff000;
constexpr uint64_t kFourGigabytes = uint64_t{1} << 32;

// The tables, in one block: the top level, the 1 GB level, four 2 MB levels for the low 4 GB, and
// the 4 KB level for its first 2 MB.
constexpr size_t kTablePages = 8;
constexpr size_t kTop = 0;
constexpr size_t kGigabytes = 1;
constexpr size_t kLowDirectories = 2;
constexpr size_t kFirstTable = 6;

physaddr_t Runtime;
PagesetRef TablePages;
physaddr_t Tables;

// Statics, since a panic allocates nothing. Linux calls the runtime services on a kernel stack of
// 16 KB as well.
char Chunk[kPanicChunkBytes];
alignas(16) uint8_t Stack[16 * 1024];

bool hasGigabytePages() {
  uint32_t eax = 0x80000000, ebx, ecx = 0, edx;
  asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
  if (eax < 0x80000001) {
    return false;
  }

  eax = 0x80000001;
  ecx = 0;
  asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
  return (edx & (1u << 26)) != 0;
}

uint64_t *table(size_t index) {
  return static_cast<uint64_t *>(physicalAddressToVirtual(Tables + index * kPageSize));
}

// Chunk 00 is the newest text, so a variable store that fills part way keeps the panic's report.
[[noreturn]] void writeChunks() {
  // The firmware may use SSE. The kernel saves that state eagerly, so this is only in case.
  asm volatile("clts");

  auto *runtime = reinterpret_cast<const RuntimeServices *>(Runtime);
  if (runtime->signature == kRuntimeSignature) {
    for (unsigned index = 0; index < kPanicChunks; ++index) {
      auto size = debugRingTail(Chunk, sizeof(Chunk), index * kPanicChunkBytes);
      if (!size) {
        break;
      }

      char16_t name[] = u"DesktopPanic00";
      name[12] = static_cast<char16_t>(u'0' + index / 10);
      name[13] = static_cast<char16_t>(u'0' + index % 10);
      if (runtime->setVariable(name, &kDesktopVariables, kAttributes, size, Chunk)) {
        break;
      }
    }
  }

  haltForever();
}
} // namespace

void prepare(physaddr_t runtime) {
  if (!runtime) {
    return;
  }

  auto gigabytes = hasGigabytePages();
  if ((runtime >= kFourGigabytes) && !gigabytes) {
    printf("Panic text: the firmware's runtime services are above 4 GB, which this processor "
           "cannot map with large pages, so a panic keeps no text.\n");
    return;
  }

  try {
    TablePages = Pageset::createContiguous(kTablePages * kPageSize, kNoAddressLimit);
  } catch (...) {
    printf("Panic text: no memory for the firmware's tables, so a panic keeps no text.\n");
    return;
  }

  Tables = TablePages->address();
  for (size_t index = 0; index < kTablePages; ++index) {
    auto *entries = table(index);
    for (size_t entry = 0; entry < 512; ++entry) {
      entries[entry] = 0;
    }
  }

  table(kTop)[0] = (Tables + kGigabytes * kPageSize) | kPresent | kWritable;
  auto *upper = table(kGigabytes);
  for (uint64_t gigabyte = 0; gigabyte < 512; ++gigabyte) {
    if (gigabyte < 4) {
      auto directory = kLowDirectories + gigabyte;
      upper[gigabyte] = (Tables + directory * kPageSize) | kPresent | kWritable;
      auto *entries = table(directory);
      for (uint64_t twoMegabytes = 0; twoMegabytes < 512; ++twoMegabytes) {
        entries[twoMegabytes] =
            ((gigabyte << 30) | (twoMegabytes << 21)) | kPresent | kWritable | kLarge;
      }
    } else if (gigabytes) {
      upper[gigabyte] = (gigabyte << 30) | kPresent | kWritable | kLarge;
    }
  }

  auto *first = table(kFirstTable);
  for (uint64_t page = 0; page < 512; ++page) {
    first[page] = (page << 12) | kPresent | kWritable;
  }
  table(kLowDirectories)[0] = (Tables + kFirstTable * kPageSize) | kPresent | kWritable;

  Runtime = runtime;
  DbgPrintf("Panic text: the runtime services are at %#llx, mapped through %s",
            static_cast<unsigned long long>(runtime), gigabytes ? "512 GB" : "4 GB");
}

void save() {
  if (!Runtime) {
    return;
  }

  // The kernel's half is the same in every address space.
  auto *current = static_cast<const uint64_t *>(
      physicalAddressToVirtual(currentPageDirectory() & kAddressMask));
  auto *top = table(kTop);
  for (size_t entry = 256; entry < 512; ++entry) {
    top[entry] = current[entry];
  }

  switchPageTables(Tables);

  asm volatile("mov %0, %%rsp\n\t"
               "call *%1\n\t"
               "ud2" ::"r"(Stack + sizeof(Stack)),
               "r"(&writeChunks)
               : "memory");
  __builtin_unreachable();
}
} // namespace desktop::kernel::panicvariables
