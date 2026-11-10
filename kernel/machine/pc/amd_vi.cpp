/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD I/O virtualization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "amd_vi.h"

#include <algorithm>
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/memory.h>
#include <machine/firmware_tables.h>
#include <utility>

namespace desktop::kernel::amdvi {
namespace {
using namespace boot::firmware;

// The registers read here, all in the first 16 KB, which every unit has.
constexpr size_t kRegisterWindow = 0x4000;
constexpr size_t kControl = 0x18;
constexpr size_t kExtendedFeatures = 0x30;
constexpr size_t kStatus = 0x2020;
constexpr uint64_t kControlEnable = 1;

// The unit's capability block in its PCI function's configuration space: a header saying what the
// unit does, then the base address register, low half first, whose bit 0 enables the registers.
constexpr uint32_t kCapabilityId = 0x0f;
constexpr uint32_t kCapabilityIotlb = 1u << 24;
constexpr uint32_t kCapabilityNpCache = 1u << 26;
constexpr uint32_t kCapabilityEfr = 1u << 27;
constexpr uint32_t kCapabilityBaseLow = 4;
constexpr uint32_t kCapabilityBaseHigh = 8;

// IVinfo's fields.
constexpr uint32_t kInformationEfr = 1u << 0;
constexpr unsigned kInformationPhysicalShift = 8;
constexpr unsigned kInformationVirtualShift = 15;
constexpr uint32_t kInformationSizeMask = 0x7f;

// More units than any PC has. Bounds the record of units already described.
constexpr size_t kMaxUnits = 16;

struct RequesterName {
  char text[8];
};

RequesterName name(Requester requester) {
  RequesterName name;
  snprintf(name.text, sizeof(name.text), "%02x:%02x.%x", requester >> 8, (requester >> 3) & 0x1f,
           requester & 7);
  return name;
}

// A run of requesters as "requester 00:01.0" or "requesters 00:01.0-ff:1f.6".
struct RequesterRunName {
  char text[32];
};

RequesterRunName name(Requester first, Requester last) {
  RequesterRunName run;
  if ((first == 0) && (last == 0xffff)) {
    snprintf(run.text, sizeof(run.text), "every requester");
  } else if (first == last) {
    snprintf(run.text, sizeof(run.text), "requester %s", name(first).text);
  } else {
    snprintf(run.text, sizeof(run.text), "requesters %s-%s", name(first).text, name(last).text);
  }

  return run;
}

// Appends to `text` as snprintf would, keeping it terminated when it fills.
template <typename... Arguments>
void append(char *text, size_t capacity, size_t &used, const char *format, Arguments... arguments) {
  if (used >= capacity) {
    return;
  }

  auto length = snprintf(text + used, capacity - used, format, arguments...);
  if (length > 0) {
    used = std::min(capacity - 1, used + static_cast<size_t>(length));
  }
}

// What a DTE setting byte lets through, as ", passing INIT, NMI" and so on, or nothing when it
// passes nothing. These are the messages interrupt remapping blocks from a driver's device.
void describeSettings(uint8_t settings, uint32_t extended, char *text, size_t capacity) {
  struct Pass {
    uint8_t bit;
    const char *name;
  };
  static constexpr Pass kPasses[] = {
      {1 << 0, "INIT"}, {1 << 1, "ExtInt"}, {1 << 2, "NMI"}, {1 << 6, "LINT0"}, {1 << 7, "LINT1"},
  };

  size_t used = 0;
  text[0] = 0;
  const char *separator = ", passing ";
  for (const auto &pass : kPasses) {
    if (settings & pass.bit) {
      append(text, capacity, used, "%s%s", separator, pass.name);
      separator = ", ";
    }
  }

  if (auto management = (settings >> 4) & 3) {
    append(text, capacity, used, ", system management %u", management);
  }

  if (extended) {
    append(text, capacity, used, ", extended settings %08x", extended);
  }
}

void describeEntry(const IvhdEntry &entry) {
  char settings[96];
  describeSettings(entry.settings, entry.extendedSettings, settings, sizeof(settings));

  switch (entry.kind) {
  case IvhdEntry::Kind::kAll:
  case IvhdEntry::Kind::kRequesters:
    printf("AMD-Vi:   %s%s\n", name(entry.first, entry.last).text, settings);
    break;

  case IvhdEntry::Kind::kAlias:
    printf("AMD-Vi:   %s as %s%s\n", name(entry.first, entry.last).text, name(entry.source).text,
           settings);
    break;

  case IvhdEntry::Kind::kSpecial: {
    auto variety = (entry.variety == IvhdEntry::kIoApic) ? "I/O APIC"
                   : (entry.variety == IvhdEntry::kHpet) ? "HPET"
                                                         : "special device";
    printf("AMD-Vi:   %s %u as %s%s\n", variety, entry.handle, name(entry.source).text, settings);
    break;
  }

  case IvhdEntry::Kind::kAcpiDevice:
    printf("AMD-Vi:   ACPI device %s%s%s%s%s%s as %s%s\n", entry.hid, entry.cid[0] ? " (" : "",
           entry.cid, entry.cid[0] ? ")" : "", entry.uid[0] ? " UID " : "", entry.uid,
           name(entry.first).text, settings);
    break;
  }
}

// The unit's capability block, through MCFG. The base address register should agree with IVHD,
// and the header says whether the unit caches entries that are not present (NpCache), which decides
// whether a new mapping needs an invalidation.
void describeCapability(const IvhdBlock &unit) {
  physaddr_t configuration = 0;
  if (!configurationAddress(unit.segment, unit.requester >> 8, (unit.requester >> 3) & 0x1f,
                            unit.requester & 7, configuration)) {
    printf("AMD-Vi:   MCFG does not map the unit's own function.\n");
    return;
  }

  auto offset = unit.capabilityOffset;
  if ((offset < 0x40) || (offset > kPageSize - 12) || (offset & 3)) {
    printf("AMD-Vi:   the capability offset %x is not in configuration space.\n", offset);
    return;
  }

  auto space = static_cast<const volatile uint8_t *>(mapIoSpace(
      configuration, kPageSize, MemoryPermissions::kRead, MemoryCache::kStrongUncacheable));
  auto read = [&](uint32_t at) { return *reinterpret_cast<const volatile uint32_t *>(space + at); };
  auto header = read(offset);
  auto base =
      (uint64_t{read(offset + kCapabilityBaseHigh)} << 32) | read(offset + kCapabilityBaseLow);
  unmapIoSpace(const_cast<uint8_t *>(space));

  if ((header & 0xff) != kCapabilityId) {
    printf("AMD-Vi:   no IOMMU capability at %x: %08x.\n", offset, header);
    return;
  }

  printf("AMD-Vi:   capability %08x (IOTLB %s, NpCache %s, EFR %s), base register %llx\n", header,
         (header & kCapabilityIotlb) ? "yes" : "no", (header & kCapabilityNpCache) ? "yes" : "no",
         (header & kCapabilityEfr) ? "yes" : "no", static_cast<unsigned long long>(base));
}

// Whether firmware left the unit translating, which would have to be undone before it is
// programmed afresh.
void describeRegisters(const IvhdBlock &unit) {
  if (!unit.registers || (unit.registers % kPageSize)) {
    printf("AMD-Vi:   registers at %llx cannot be read.\n",
           static_cast<unsigned long long>(unit.registers));
    return;
  }

  auto registers = static_cast<const volatile uint8_t *>(mapIoSpace(
      unit.registers, kRegisterWindow, MemoryPermissions::kRead, MemoryCache::kStrongUncacheable));
  auto read = [&](size_t at) {
    return *reinterpret_cast<const volatile uint64_t *>(registers + at);
  };
  auto control = read(kControl);
  auto features = read(kExtendedFeatures);
  auto status = read(kStatus);
  unmapIoSpace(const_cast<uint8_t *>(registers));

  printf("AMD-Vi:   %s at the hand-off: control %016llx, status %016llx, extended features "
         "%016llx\n",
         (control & kControlEnable) ? "translating" : "off",
         static_cast<unsigned long long>(control), static_cast<unsigned long long>(status),
         static_cast<unsigned long long>(features));
}

void describeUnit(const IvhdBlock &unit) {
  printf("AMD-Vi: unit %s in segment %u, registers at %llx, described by IVHD type %02xh\n",
         name(unit.requester).text, unit.segment, static_cast<unsigned long long>(unit.registers),
         unit.type);
  describeCapability(unit);
  describeRegisters(unit);

  for (const auto &entry : unit.entries) {
    describeEntry(entry);
  }
}

void describeRange(const IvmdBlock &range) {
  char flags[64];
  size_t used = 0;
  flags[0] = 0;
  const char *separator = "";
  for (auto [bit, label] :
       {std::pair{IvmdBlock::kUnity, "unity"}, std::pair{IvmdBlock::kRead, "read"},
        std::pair{IvmdBlock::kWrite, "write"}, std::pair{IvmdBlock::kExclusion, "exclusion"}}) {
    if (range.flags & bit) {
      append(flags, sizeof(flags), used, "%s%s", separator, label);
      separator = ", ";
    }
  }

  printf("AMD-Vi: memory %llx-%llx for %s: %s\n", static_cast<unsigned long long>(range.start),
         static_cast<unsigned long long>(range.start + range.length - 1),
         name(range.first, range.last).text, used ? flags : "no flags");
}

uint32_t unitKey(const IvhdBlock &unit) { return (uint32_t{unit.segment} << 16) | unit.requester; }
} // namespace

void discover() {
  const auto &tables = readTables();
  if (!tables.hasIvrs) {
    DbgPrintf("No IVRS; firmware describes no AMD-Vi unit");
    return;
  }

  auto information = tables.ivrsInformation;
  printf("AMD-Vi: IVRS information %08x: %u-bit physical and %u-bit virtual addresses, %s\n",
         information, (information >> kInformationPhysicalShift) & kInformationSizeMask,
         (information >> kInformationVirtualShift) & kInformationSizeMask,
         (information & kInformationEfr) ? "feature copies valid" : "no feature copies");

  // Each unit once, from the highest IVHD type firmware gives for it, the first such block if
  // there are several.
  uint32_t described[kMaxUnits];
  size_t describedCount = 0;
  for (const auto &block : ivrsBlocks()) {
    if (block.kind != IvrsBlock::Kind::kHardware) {
      continue;
    }

    auto key = unitKey(block.hardware);
    if (std::find(described, described + describedCount, key) != described + describedCount) {
      continue;
    }

    if (describedCount == kMaxUnits) {
      printf("AMD-Vi: IVRS describes more than %zu units; the rest are not shown.\n", kMaxUnits);
      break;
    }

    auto best = block.hardware;
    for (const auto &other : ivrsBlocks()) {
      if ((other.kind == IvrsBlock::Kind::kHardware) && (unitKey(other.hardware) == key) &&
          (other.hardware.type > best.type)) {
        best = other.hardware;
      }
    }

    describeUnit(best);
    described[describedCount++] = key;
  }

  for (const auto &block : ivrsBlocks()) {
    if (block.kind == IvrsBlock::Kind::kMemory) {
      describeRange(block.memory);
    }
  }
}
} // namespace desktop::kernel::amdvi
