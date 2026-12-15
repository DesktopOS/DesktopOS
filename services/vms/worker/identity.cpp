/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a guest's processors say they are
 *   Desktop VM Manager
 **********************************************************/
#include "identity.h"
#include <algorithm>
#include <string.h>

namespace desktop::vms::worker {
namespace {
constexpr uint32_t kHypervisorLeaf = 0x40000000;
constexpr uint32_t kKvmFeaturesLeaf = 0x40000001;

// What the guest has of KVM's interface (VcpuParavirtualState): that port 0x80 is no use as a
// delay, the steal time record, ending an interrupt by a byte in memory, dropping the translations
// of a processor that has lost the host's as it next runs, and a call that interrupts several
// processors.
//
// Left out are KVM's clock, since Linux uses the time stamp counter; page faults Linux is told it
// may wait for; and the calls that wake a processor halted for a lock, or give way to one that has
// lost the host's, which make no difference where the kernel has one that spins give way
// (kernel/guests.md#the-paravirtual-interface).
constexpr uint32_t kKvmFeatures = (1u << 1) | (1u << 5) | (1u << 6) | (1u << 9) | (1u << 11);
constexpr uint32_t kExtended = 0x80000000;
constexpr uint32_t kMostBasicLeaf = 0xd;
constexpr uint32_t kMostExtendedLeaf = 0x80000008;

// What leaf 1 passes on from the host: in ecx SSE3, PCLMULQDQ, SSSE3, FMA, CMPXCHG16B, PCIDs,
// SSE4.1, SSE4.2, MOVBE, POPCNT, AES, XSAVE, AVX, F16C and RDRAND; in edx FPU, VME, DE, PSE, TSC,
// MSR, PAE, CX8, APIC, SEP, MTRR, PGE, CMOV, PAT, PSE36, CLFLUSH, MMX, FXSR, SSE and SSE2. Machine
// checks, monitor/mwait, performance counters and virtualization are left out, since the kernel
// switches none of them for a guest.
constexpr uint32_t kLeaf1Ecx = (1u << 0) | (1u << 1) | (1u << 9) | (1u << 12) | (1u << 13) |
                               (1u << 17) | (1u << 19) | (1u << 20) | (1u << 22) | (1u << 23) |
                               (1u << 25) | (1u << 26) | (1u << 28) | (1u << 29) | (1u << 30);
constexpr uint32_t kLeaf1Edx = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) |
                               (1u << 5) | (1u << 6) | (1u << 8) | (1u << 9) | (1u << 11) |
                               (1u << 12) | (1u << 13) | (1u << 15) | (1u << 16) | (1u << 17) |
                               (1u << 19) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
constexpr uint32_t kX2Apic = 1u << 21;
constexpr uint32_t kTscDeadline = 1u << 24;
constexpr uint32_t kOsXsave = 1u << 27;
constexpr uint32_t kHypervisor = 1u << 31;
constexpr uint32_t kThreads = 1u << 28;

// Leaf 7: FSGSBASE, BMI1, AVX2, SMEP, BMI2, ERMS, INVPCID, RDSEED, ADX, SMAP, CLFLUSHOPT, CLWB and
// SHA in ebx; GFNI, VAES, VPCLMULQDQ and RDPID in ecx; fast short rep movs in edx. Protection keys,
// AVX-512 and what needs state beyond AVX's are left out.
constexpr uint32_t kLeaf7Ebx = (1u << 0) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 8) |
                               (1u << 9) | (1u << 10) | (1u << 18) | (1u << 19) | (1u << 20) |
                               (1u << 23) | (1u << 24) | (1u << 29);
constexpr uint32_t kLeaf7Ecx = (1u << 8) | (1u << 9) | (1u << 10) | (1u << 22);
constexpr uint32_t kLeaf7Edx = 1u << 4;

// Leaf 7's subleaf 1: SHA512, SM3, SM4, AVX-VNNI, fast zero-length rep movs, fast short rep stos,
// fast short rep cmps and scas, and AVX-IFMA in eax; AVX-VNNI-INT8, AVX-NE-CONVERT and
// AVX-VNNI-INT16 in edx.
constexpr uint32_t kLeaf7SecondEax = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 4) | (1u << 10) |
                                     (1u << 11) | (1u << 12) | (1u << 23);
constexpr uint32_t kLeaf7SecondEdx = (1u << 4) | (1u << 5) | (1u << 10);

// Extended leaf 1: LAHF, LZCNT, SSE4A, misaligned SSE, PREFETCHW, XOP, FMA4 and TBM in ecx; in edx
// SYSCALL, NX, MMXEXT, 1 GB pages, RDTSCP and long mode, with leaf 1's bits AMD repeats here.
constexpr uint32_t kExtendedEcx = (1u << 0) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) |
                                  (1u << 11) | (1u << 16) | (1u << 21);
constexpr uint32_t kExtendedEdx = (kLeaf1Edx & 0x0183f3ff) | (1u << 11) | (1u << 20) | (1u << 22) |
                                  (1u << 26) | (1u << 27) | (1u << 29);

// Extended leaf 8: CLZERO, and that fxsave and xsave always save the x87 error pointers, without
// which Linux clears them at each switch of programs.
constexpr uint32_t kExtendedAddressEbx = (1u << 0) | (1u << 2);

// The extended state the guest may enable, and the size of the area that holds it.
constexpr uint64_t kGuestStates = 7;
uint32_t stateSize(uint64_t states) { return (states & 4) ? 832 : 576; }

// Leaf 4: a subleaf for each cache, until one whose type is zero.
constexpr uint32_t kCachesLeaf = 4;
constexpr uint32_t kMostCaches = 8;
constexpr uint32_t kCacheType = 0x1f;
constexpr uint32_t cacheLevel(uint32_t eax) { return (eax >> 5) & 7; }

// Whether a leaf describes caches. Every other leaf's answer here is the same on all of a hybrid
// host's processors.
bool describesCaches(uint32_t leaf) {
  return (leaf == 2) || (leaf == kCachesLeaf) || (leaf == 0x80000005) || (leaf == 0x80000006);
}
} // namespace

Identity::Identity(Host host, uint32_t processors) : processors_(processors) {
  while ((1u << bits_) < processors_) {
    ++bits_;
  }

  auto basic = std::min(host(0, 0).eax, kMostBasicLeaf);
  auto extended = std::min(host(kExtended, 0).eax, kMostExtendedLeaf);
  auto keep = [&](uint32_t leaf, uint32_t subleaf, const Leaf &answer) {
    if (leaf <= ((leaf < kExtended) ? basic : extended)) {
      leaves_[{leaf, subleaf}] = answer;
    }
  };

  auto most = host(0, 0);
  keep(0, 0, {basic, most.ebx, most.ecx, most.edx});

  // The bytes clflush flushes are the only part of ebx that is the same on every processor.
  auto first = host(1, 0);
  keep(1, 0,
       {first.eax, (first.ebx & 0xff00) | ((1u << bits_) << 16),
        (first.ecx & kLeaf1Ecx) | kX2Apic | kTscDeadline | kHypervisor,
        (first.edx & kLeaf1Edx) | ((processors_ > 1) ? kThreads : 0)});

  // Its APIC timer runs whatever the processor's power state.
  keep(6, 0, {1u << 2, 0, 0, 0});

  if (basic >= 7) {
    auto features = host(7, 0);
    auto subleaves = std::min(features.eax, 1u);
    keep(7, 0,
         {subleaves, features.ebx & kLeaf7Ebx, features.ecx & kLeaf7Ecx, features.edx & kLeaf7Edx});
    if (subleaves) {
      auto more = host(7, 1);
      keep(7, 1, {more.eax & kLeaf7SecondEax, 0, 0, more.edx & kLeaf7SecondEdx});
    }
  }

  // The sizes of the states enabled are the asking processor's. XSAVEOPT, XSAVEC and XGETBV with
  // ecx 1 are passed on, and not XSAVES.
  if (basic >= 0xd) {
    auto states = host(0xd, 0).eax & static_cast<uint32_t>(kGuestStates);
    keep(0xd, 0, {states, 0, stateSize(states), 0});
    keep(0xd, 1, {host(0xd, 1).eax & 7, 0, 0, 0});
    keep(0xd, 2, host(0xd, 2));
  }

  auto vendor = host(kExtended, 0);
  keep(kExtended, 0, {extended, vendor.ebx, vendor.ecx, vendor.edx});
  auto more = host(0x80000001, 0);
  keep(0x80000001, 0, {more.eax, more.ebx, more.ecx & kExtendedEcx, more.edx & kExtendedEdx});
  for (uint32_t leaf = 0x80000002; leaf <= 0x80000004; ++leaf) {
    keep(leaf, 0, host(leaf, 0));
  }
  // The time stamp counter runs at one rate.
  keep(0x80000007, 0, {0, 0, 0, 1u << 8});
  auto addresses = host(0x80000008, 0);
  keep(0x80000008, 0,
       {addresses.eax & 0xffff, addresses.ebx & kExtendedAddressEbx,
        (bits_ << 12) | (processors_ - 1), 0});

  keepCaches(host);
}

void Identity::keepCaches(Host host) {
  auto basic = leaves_[{0, 0}].eax;
  auto extended = leaves_[{kExtended, 0}].eax;
  if (basic >= 2) {
    leaves_[{2, 0}] = host(2, 0);
  }
  for (uint32_t leaf = 0x80000005; (leaf <= 0x80000006) && (leaf <= extended); ++leaf) {
    leaves_[{leaf, 0}] = host(leaf, 0);
  }

  // Intel's caches, each processor's own but for the last level, which they all share. The host's
  // may be shared otherwise, but a guest's processor stays on none of the host's.
  if (basic < kCachesLeaf) {
    return;
  }
  uint32_t last = 0;
  uint32_t count = 0;
  for (; count < kMostCaches; ++count) {
    auto cache = host(kCachesLeaf, count);
    if (!(cache.eax & kCacheType)) {
      break;
    }
    last = std::max(last, cacheLevel(cache.eax));
    leaves_[{kCachesLeaf, count}] = cache;
  }
  auto others = (1u << bits_) - 1;
  for (uint32_t index = 0; index < count; ++index) {
    auto &cache = leaves_[{kCachesLeaf, index}];
    auto shared = (last > 1) && (cacheLevel(cache.eax) == last);
    cache.eax = (cache.eax & 0x3fff) | ((shared ? others : 0) << 14) | (others << 26);
  }
}

Identity::Leaf Identity::answer(uint32_t leaf, uint32_t subleaf, const Asker &asker) const {
  // KVM's signature, so that Linux keeps the x2APIC mode the processors start in, which it does
  // only under a hypervisor it knows, and what of KVM's interface it has.
  if (leaf == kHypervisorLeaf) {
    Leaf signature = {kKvmFeaturesLeaf, 0, 0, 0};
    memcpy(&signature.ebx, "KVMK", 4);
    memcpy(&signature.ecx, "VMKV", 4);
    memcpy(&signature.edx, "M\0\0\0", 4);
    return signature;
  }
  if (leaf == kKvmFeaturesLeaf) {
    return {kKvmFeatures, 0, 0, 0};
  }

  // The processors' places: each a core with one thread, in one package.
  if ((leaf == 0xb) && (leaves_.at({0, 0}).eax >= 0xb)) {
    constexpr uint32_t kThreadLevel = 1u << 8;
    constexpr uint32_t kCoreLevel = 2u << 8;
    switch (subleaf) {
    case 0:
      return {0, 1, kThreadLevel, asker.number};
    case 1:
      return {bits_, processors_, kCoreLevel | 1, asker.number};
    default:
      return {0, 0, subleaf & 0xff, asker.number};
    }
  }

  // Subleaves are only these leaves'; the others answer the same whatever the subleaf.
  auto indexed = (leaf == kCachesLeaf) || (leaf == 7) || (leaf == 0xd);
  auto found = leaves_.find({leaf, indexed ? subleaf : 0});
  if (found == leaves_.end()) {
    return {};
  }
  auto answer = found->second;
  if (leaf == 1) {
    answer.ebx |= asker.number << 24;
    answer.ecx |= asker.extendedStates ? kOsXsave : 0;
  } else if ((leaf == 0xd) && (subleaf < 2)) {
    answer.ebx = stateSize(asker.states);
  }
  return answer;
}

uint64_t Identity::features() const {
  // FNV-1a, over each leaf's place and answer.
  uint64_t hash = 0xcbf29ce484222325;
  auto add = [&hash](uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
      hash = (hash ^ ((value >> shift) & 0xff)) * 0x100000001b3;
    }
  };
  for (const auto &[place, answer] : leaves_) {
    if (describesCaches(place.first)) {
      continue;
    }
    for (auto value : {place.first, place.second, answer.eax, answer.ebx, answer.ecx, answer.edx}) {
      add(value);
    }
  }
  return hash;
}

void Identity::save(Saved &saved) const {
  saved.put(static_cast<uint32_t>(leaves_.size()));
  for (const auto &[place, answer] : leaves_) {
    saved.put(place.first).put(place.second).put(answer);
  }
}

bool Identity::load(Loaded &loaded) {
  uint32_t count = 0;
  if (!loaded.get(count)) {
    return false;
  }
  std::map<std::pair<uint32_t, uint32_t>, Leaf> leaves;
  for (uint32_t index = 0; index < count; ++index) {
    uint32_t leaf = 0, subleaf = 0;
    Leaf answer;
    if (!loaded.get(leaf) || !loaded.get(subleaf) || !loaded.get(answer)) {
      return false;
    }
    leaves[{leaf, subleaf}] = answer;
  }
  if (!leaves.contains({0, 0})) {
    return false;
  }
  leaves_ = std::move(leaves);
  return true;
}
} // namespace desktop::vms::worker
