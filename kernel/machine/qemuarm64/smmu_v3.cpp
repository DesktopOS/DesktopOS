/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Arm SMMUv3
 *   Desktop Kernel Core Component
 **********************************************************/
#include "smmu_v3.h"

#include <cstdio>

namespace desktop::kernel::smmuv3 {
namespace {
// The registers read here, all in the first page of the unit's first 64 KB.
constexpr size_t kIdr0 = 0x0;
constexpr size_t kIdr1 = 0x4;
constexpr size_t kIdr5 = 0x14;
constexpr size_t kAidr = 0x1c;
constexpr size_t kCr0 = 0x20;
constexpr size_t kGbpa = 0x44;

// IDR0: the translation stages, the stream table's levels, what the unit's own accesses are, and
// the optional protocols.
constexpr uint32_t kIdr0Stage2 = 1u << 0;
constexpr uint32_t kIdr0Stage1 = 1u << 1;
constexpr uint32_t kIdr0Coherent = 1u << 4;
constexpr uint32_t kIdr0Ats = 1u << 10;
constexpr uint32_t kIdr0Asid16 = 1u << 12;
constexpr uint32_t kIdr0Msi = 1u << 13;
constexpr uint32_t kIdr0Pri = 1u << 16;
constexpr unsigned kIdr0StreamTableShift = 27;

// IDR1: stream and substream ID widths.
constexpr uint32_t kIdr1StreamBits = 0x3f;
constexpr unsigned kIdr1SubstreamShift = 6;
constexpr uint32_t kIdr1SubstreamBits = 0x1f;

// IDR5: output address size and translation granules.
constexpr uint32_t kIdr5OutputSize = 7;
constexpr uint32_t kIdr5Granule4K = 1u << 4;
constexpr uint32_t kIdr5Granule16K = 1u << 5;
constexpr uint32_t kIdr5Granule64K = 1u << 6;
constexpr unsigned kOutputSizes[] = {32, 36, 40, 42, 44, 48, 52};

constexpr uint32_t kCr0Enable = 1u << 0;
constexpr uint32_t kGbpaAbort = 1u << 20;

// A requester as "00:01.0", or its number when it does not fit one.
struct RequesterName {
  char text[12];
};

RequesterName name(uint32_t requester) {
  RequesterName name;
  if (requester > 0xffff) {
    snprintf(name.text, sizeof(name.text), "%x", requester);
  } else {
    snprintf(name.text, sizeof(name.text), "%02x:%02x.%x", requester >> 8, (requester >> 3) & 0x1f,
             requester & 7);
  }

  return name;
}

void describeInterrupts(const boot::SmmuDescription &unit) {
  if (unit.combinedInterrupt) {
    printf("SMMUv3:   one interrupt for everything, %u\n", unit.combinedInterrupt);
    return;
  }

  printf("SMMUv3:   interrupts: events %u, PRI %u, command sync %u, global errors %u (0 is none)\n",
         unit.eventInterrupt, unit.priInterrupt, unit.syncInterrupt, unit.errorInterrupt);
}

void describeUnit(const boot::SmmuDescription &unit) {
  printf("SMMUv3: unit at %llx, %llu KB of registers%s\n",
         static_cast<unsigned long long>(unit.registers.start),
         static_cast<unsigned long long>(unit.registers.size / 1024),
         unit.coherent ? ", coherent" : ", not coherent");

  if ((unit.registers.start % kPageSize) || (unit.registers.size < kPageSize)) {
    printf("SMMUv3:   its registers cannot be read.\n");
    return;
  }

  auto registers = static_cast<const volatile uint8_t *>(mapIoSpace(
      unit.registers.start, kPageSize, MemoryPermissions::kRead, MemoryCache::kStrongUncacheable));
  auto read = [&](size_t at) {
    return *reinterpret_cast<const volatile uint32_t *>(registers + at);
  };
  auto idr0 = read(kIdr0);
  auto idr1 = read(kIdr1);
  auto idr5 = read(kIdr5);
  auto aidr = read(kAidr);
  auto cr0 = read(kCr0);
  auto gbpa = read(kGbpa);
  unmapIoSpace(const_cast<uint8_t *>(registers));

  auto outputSize = idr5 & kIdr5OutputSize;
  printf("SMMUv3:   version 3.%u; stage 1 %s, stage 2 %s; %s stream table; %u-bit streams, "
         "%u-bit substreams, %u-bit output addresses\n",
         aidr & 0xf, (idr0 & kIdr0Stage1) ? "yes" : "no", (idr0 & kIdr0Stage2) ? "yes" : "no",
         ((idr0 >> kIdr0StreamTableShift) & 3) ? "two-level" : "linear", idr1 & kIdr1StreamBits,
         (idr1 >> kIdr1SubstreamShift) & kIdr1SubstreamBits,
         outputSize < countof(kOutputSizes) ? kOutputSizes[outputSize] : 0);
  printf("SMMUv3:   granules%s%s%s; coherent walks %s, 16-bit ASIDs %s, message interrupts %s, "
         "ATS %s, PRI %s (IDR0 %08x)\n",
         (idr5 & kIdr5Granule4K) ? " 4K" : "", (idr5 & kIdr5Granule16K) ? " 16K" : "",
         (idr5 & kIdr5Granule64K) ? " 64K" : "", (idr0 & kIdr0Coherent) ? "yes" : "no",
         (idr0 & kIdr0Asid16) ? "yes" : "no", (idr0 & kIdr0Msi) ? "yes" : "no",
         (idr0 & kIdr0Ats) ? "yes" : "no", (idr0 & kIdr0Pri) ? "yes" : "no", idr0);
  printf("SMMUv3:   %s at the hand-off: CR0 %08x, GBPA %08x (%s while off)\n",
         (cr0 & kCr0Enable) ? "translating" : "off", cr0, gbpa,
         (gbpa & kGbpaAbort) ? "aborting" : "bypassing");
  describeInterrupts(unit);
}
} // namespace

void discover(const boot::IommuDescription &description) {
  for (size_t i = 0; i < description.unitCount; ++i) {
    describeUnit(description.units[i]);
  }

  for (size_t i = 0; i < description.streamCount; ++i) {
    const auto &streams = description.streams[i];
    auto last = streams.requesterBase + streams.count - 1;
    printf("SMMUv3: requesters %s-%s, masked with %x, as streams %x-%x of the unit at %llx\n",
           name(streams.requesterBase).text, name(last).text, description.requesterMask,
           streams.streamBase, streams.streamBase + streams.count - 1,
           static_cast<unsigned long long>(description.units[streams.unit].registers.start));
  }
}
} // namespace desktop::kernel::smmuv3
