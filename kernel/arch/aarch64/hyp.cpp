/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The kernel's part at EL2
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/hyp.h>
#include <arch/pte.h>
#include <bit>
#include <kernel/boot.h>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>

namespace desktop::kernel {

uint8_t HypervisorPresent;
uint8_t HostExtensionsFixed;

namespace {
constexpr unsigned kMostProcessors = 256;

// Each processor's HypProcessor, through the direct map.
HypProcessor *Hyps[kMostProcessors];

HypDescription Description;

// The root of EL2's translation.
physaddr_t Root;

// The stage 2 tables that map every address to itself, and the VTCR_EL2 they are walked with. Zero
// where there are none.
physaddr_t Identity;
uint64_t IdentityControl;

// What a call returns when EL2 could not finish it.
constexpr uint64_t kHypFailed = ~uint64_t{1};

// HCR_EL2.
constexpr uint64_t kHcrRegisterWidth = uint64_t{1} << 31;  // EL1 is AArch64
constexpr uint64_t kHcrKeys = uint64_t{1} << 40;           // APK: key registers not trapped
constexpr uint64_t kHcrAuthentication = uint64_t{1} << 41; // API: instructions not trapped

// TCR_EL2 and VTCR_EL2: inner-shareable write-back walks of 4 KB granules, with bit 31 (and bit
// 23 of TCR_EL2) reserved as one.
constexpr uint64_t kTcrWalks = (1 << 8) | (1 << 10) | (3 << 12);
constexpr uint64_t kTcrReserved = (uint64_t{1} << 31) | (1 << 23);
constexpr uint64_t kVtcrReserved = uint64_t{1} << 31;
constexpr uint64_t kVtcrWideVmids = 1 << 19;

// SCTLR_EL2 without VHE: its reserved-as-one bits, translation, data and instruction caches, and
// stack alignment checks.
constexpr uint64_t kSctlr = 0x30c50830 | (1 << 0) | (1 << 2) | (1 << 3) | (1 << 12);

// Descriptors of EL2's identity map: normal write-back, inner shareable, accessed, AP[1] (reserved
// as one where there is one exception level), writable and executable.
constexpr uint64_t kValid = 1 << 0;
constexpr uint64_t kTableOrPage = 1 << 1;
constexpr uint64_t kAddressMask = 0x0000fffffffff000;
constexpr uint64_t kLeaf = kValid | (kMairNormal << 2) | (1 << 6) | (3 << 8) | (1 << 10);

// The table `entry` points at, made if there is none.
uint64_t *tableAt(uint64_t &entry) {
  if (!(entry & kValid)) {
    entry = allocatePage(true) | kValid | kTableOrPage;
    countKernelPages(KernelUse::kTables, 1);
  }

  assert(entry & kTableOrPage);
  return static_cast<uint64_t *>(physicalAddressToVirtual(entry & kAddressMask));
}

// Maps [start, end) at its own address, with the largest blocks that fit.
void mapIdentity(physaddr_t start, physaddr_t end) {
  auto root = static_cast<uint64_t *>(physicalAddressToVirtual(Root));
  for (auto address = start; address < end;) {
    auto *level1 = tableAt(root[(address >> 39) & 511]);
    auto &block = level1[(address >> 30) & 511];
    if (!(address % kLargePageSize) && (end - address >= kLargePageSize)) {
      block = address | kLeaf;
      address += kLargePageSize;
      continue;
    }

    auto *level2 = tableAt(block);
    auto &medium = level2[(address >> 21) & 511];
    if (!(address % kMediumPageSize) && (end - address >= kMediumPageSize)) {
      medium = address | kLeaf;
      address += kMediumPageSize;
      continue;
    }

    auto *level3 = tableAt(medium);
    level3[(address >> 12) & 511] = address | kLeaf | kTableOrPage;
    address += kPageSize;
  }
}

uint64_t field(uint64_t value, unsigned shift, unsigned bits = 4) {
  return (value >> shift) & ((uint64_t{1} << bits) - 1);
}

// Bits of physical address for ID_AA64MMFR0_EL1.PARange, up to 48: TCR_EL2 and VTCR_EL2 take the
// same encoding, and 52 bits would need the descriptors' other format.
unsigned addressBits(uint64_t range) {
  static constexpr unsigned kBits[] = {32, 36, 40, 42, 44, 48};
  return kBits[std::min<uint64_t>(range, std::size(kBits) - 1)];
}

// Works out the machine-wide values, and builds EL2's map of memory, on the boot processor.
void describe() {
  uint64_t memory, memory1, isa1, isa2;
  asm volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(memory));
  asm volatile("mrs %0, id_aa64mmfr1_el1" : "=r"(memory1));
  asm volatile("mrs %0, id_aa64isar1_el1" : "=r"(isa1));
  asm volatile("mrs %0, id_aa64isar2_el1" : "=r"(isa2));

  auto range = std::min<uint64_t>(field(memory, 0), 5);
  Description.wideVmids = field(memory1, 4) == 2;
  Description.keys = field(isa1, 4) || field(isa1, 8) || field(isa1, 24) || field(isa1, 28) ||
                     field(isa2, 8) || field(isa2, 12);

  // A guest's translation starts at level 1, one table that VTTBR_EL2 names, so its addresses have
  // at most 39 bits. That is 512 GB, more than any guest is given, and it spares the tables a
  // guest's address space shares with a process's the root that 40 or more bits would need.
  Description.addressBits = std::min(addressBits(range), 39u);
  Description.startLevel = 1;
  Description.vtcr = (64 - Description.addressBits) | (1 << 6) | kTcrWalks | (range << 16) |
                     (Description.wideVmids ? kVtcrWideVmids : 0) | kVtcrReserved;

  Description.hcr = kHcrRegisterWidth | (Description.keys ? (kHcrKeys | kHcrAuthentication) : 0);
  Description.cptr = 0x33ff;

  Root = allocatePage(true);
  countKernelPages(KernelUse::kTables, 1);

  PhysicalRange ranges[64];
  auto count = physicalRanges(ranges, std::size(ranges));
  for (size_t i = 0; i < std::min(count, std::size(ranges)); ++i) {
    mapIdentity(ranges[i].start, ranges[i].start + ranges[i].size);
  }

  asm volatile("dsb ish" ::: "memory");
}

// Builds stage 2 tables that map every physical address to itself, read, write and execute, with
// the type stage 1 gives it: in 32 MB blocks, under a level 1 table with an entry for each 64 GB.
// Blocks of 16 KB pages, since an M1 Pro walks none of 4 KB ones past the first terabyte, where its
// RAM starts. An address of 37 bits or more starts at level 1, and 42 bits take 1 MB of tables.
void describeIdentity() {
  constexpr unsigned kTableOrder = 2;
  constexpr size_t kEntries = 2048;
  constexpr unsigned kBlockShift = 25, kTableShift = 36;
  constexpr uint64_t kBlock = kValid | (0xf << 2) | (3 << 6) | (3 << 8) | (1 << 10);

  uint64_t part, memory;
  asm volatile("mrs %0, midr_el1" : "=r"(part));
  asm volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(memory));
  constexpr uint64_t kApple = 0x61;
  auto range = field(memory, 0);
  auto bits = addressBits(range);
  if ((field(part, 24, 8) != kApple) || (field(memory, 32) != 2) || (bits <= kTableShift) ||
      (bits > 42)) {
    return;
  }

  auto tables = size_t{1} << (bits - kTableShift);
  auto order = kTableOrder + static_cast<unsigned>(std::bit_width(tables - 1));
  auto root = allocatePages(kTableOrder, true);
  auto blocks = allocatePages(order, false);
  countKernelPages(KernelUse::kTables, (size_t{1} << kTableOrder) + (size_t{1} << order));

  auto *level1 = static_cast<uint64_t *>(physicalAddressToVirtual(root));
  auto *level2 = static_cast<uint64_t *>(physicalAddressToVirtual(blocks));
  for (size_t i = 0; i < tables; ++i) {
    level1[i] = (blocks + i * kEntries * sizeof(uint64_t)) | kValid | kTableOrPage;
  }
  for (size_t i = 0; i < tables * kEntries; ++i) {
    level2[i] = (uint64_t{i} << kBlockShift) | kBlock;
  }
  asm volatile("dsb ish" ::: "memory");

  Identity = root;
  IdentityControl = (64 - bits) | (2 << 6) | kTcrWalks | (2 << 14) | (range << 16) | kVtcrReserved;
}

// Turns stage 2 translation on for EL1 and EL0 if this is one of the fast cores of Apple's
// processors, which prefetch nothing from memory for either without it (kernel/guests.md#aarch64).
// The efficient ones do, and stage 2 would only slow them.
void initializeIdentity(bool first) {
  if (first) {
    describeIdentity();
    reportPrintf("Stage 2: %s",
                 Identity ? "on for the fast cores, every address mapped to itself" : "off");
  }
  uint64_t affinity;
  asm volatile("mrs %0, mpidr_el1" : "=r"(affinity));
  constexpr uint64_t kFast = 1 << 16;
  if (Identity && (affinity & kFast) &&
      hypCall(HypCall::kIdentity, IdentityControl, Identity).x[0]) {
    panic("EL2 refused stage 2 translation");
  }
}

// Turns on EL2's translation and vectors on this processor, through the stub.
void initialize(physaddr_t processor) {
  uint64_t memory;
  asm volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(memory));
  auto tcr = 16 | kTcrWalks | (std::min<uint64_t>(field(memory, 0), 5) << 16) | kTcrReserved;

  register uint64_t x0 asm("x0") = static_cast<uint64_t>(HypCall::kInitialize);
  register uint64_t x1 asm("x1") = Root;
  register uint64_t x2 asm("x2") = tcr;
  register uint64_t x3 asm("x3") = kMairValue;
  register uint64_t x4 asm("x4") = kSctlr;
  register uint64_t x5 asm("x5") = boot::virtualAddressToPhysical(hypVectors);
  register uint64_t x6 asm("x6") = processor;
  register uint64_t x7 asm("x7") = processor + kPageSize;
  register uint64_t x8 asm("x8") = Description.vtcr;
  register uint64_t x9 asm("x9") = Description.hcr;
  asm volatile("hvc #0"
               : "+r"(x0)
               : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6), "r"(x7), "r"(x8), "r"(x9)
               : "memory");

  if (x0) {
    panic("EL2 refused to start");
  }
}
} // namespace

HypResult hypCall(HypCall call, uint64_t first, uint64_t second) {
  register uint64_t x0 asm("x0") = static_cast<uint64_t>(call);
  register uint64_t x1 asm("x1") = first;
  register uint64_t x2 asm("x2") = second;
  register uint64_t x3 asm("x3");
  asm volatile("hvc #0"
               : "+r"(x0), "+r"(x1), "+r"(x2), "=r"(x3)
               :
               : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
                 "x16", "x17", "memory", "cc");

  if (x0 == kHypFailed) {
    DbgPrintf("EL2 took an exception: syndrome %lx at %lx, address %lx", x1, x2, x3);
    panic("EL2 took an exception");
  }

  return {{x0, x1, x2, x3}};
}

void initializeHypervisor() {
  auto number = currentPcb()->number;
  if (!HypervisorPresent) {
    if (!number) {
      reportPrintf("Guests: off, the kernel has nothing at EL2");
    }
    if (HostExtensionsFixed) {
      initializeIdentity(!number);
    }
    return;
  }

  if (number >= kMostProcessors) {
    panic("There are more processors than EL2 supports");
  }

  if (!number) {
    describe();
  }

  auto page = allocatePage(true);
  countKernelPages(KernelUse::kTables, 1);
  auto &processor = *static_cast<HypProcessor *>(physicalAddressToVirtual(page));
  Hyps[number] = &processor;
  initialize(page);

  if (!number) {
    auto registers = hypCall(HypCall::kDescribe);
    auto interface = registers.x[0];
    Description.lists = field(interface, 0, 5) + 1;
    Description.priorityRegisters = 1u << (field(interface, 26, 3) + 1 - 5);
    Description.mdcr = registers.x[1];
    Description.cnthctl = registers.x[3];
    Description.blocks = commandLineNumber("guestlarge", 1);
    Description.present = true;

    reportPrintf("Guests: EL2, %u list registers, %u-bit guest addresses, %u-bit VMIDs, "
                 "2 MB pages %s",
                 Description.lists, Description.addressBits, Description.wideVmids ? 16 : 8,
                 Description.blocks ? "on" : "off");
  }

  uint64_t affinity, identity;
  asm volatile("mrs %0, mpidr_el1" : "=r"(affinity));
  asm volatile("mrs %0, midr_el1" : "=r"(identity));

  processor.lists = Description.lists;
  processor.priorityRegisters = Description.priorityRegisters;
  processor.keys = Description.keys;
  processor.hcr = Description.hcr;
  processor.mdcr = Description.mdcr;
  processor.cptr = Description.cptr;
  processor.cnthctl = Description.cnthctl;
  processor.affinity = affinity;
  processor.identity = identity;
}

const HypDescription &hypDescription() { return Description; }

HypProcessor &hypProcessor() { return *Hyps[currentPcb()->number]; }
} // namespace desktop::kernel
